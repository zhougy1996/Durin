#include "PSOPrecacheMaterial.h"
#include "Materials/MaterialInterface.h"
#include "PSOPrecache.h"
#include "PipelineStateCache.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "Templates/AtomicSharedPtr.h"

#include "Shader/ShaderCompilerCore.h"
#include "RHIDefinitions.h"
#include "RHIResources.h"

namespace Durin
{
	static std::atomic<uint64> NextMaterialPSORequestId = 1;
	static auto AllocateMaterialPSORequestId() -> uint64
	{
		auto Current = NextMaterialPSORequestId.load();
		while (Current != std::numeric_limits<uint64>::max())
			if (NextMaterialPSORequestId.compare_exchange_weak(Current, Current + 1)) return Current;
		return 0;
	}
	enum class EPSOPhase : uint8 { Pending, Completed, Retired };
#if PSO_PRECACHING_VALIDATE
	struct FMaterialPSOValidationBatch
	{
		std::vector<std::shared_ptr<PSOPrecacheValidation::FRecord>> Records;

		auto Track(const FPSOPrecacheDataArray& Initializers) -> void
		{
			if (!PSOPrecacheValidation::IsEnabled()) return;
			Records.reserve(Initializers.size());
			for (const auto& Data : Initializers) Records.push_back(PSOPrecacheValidation::Track(Data));
		}

		auto Admit(size_t Index, const FPipelineState& Pipeline) -> void
		{
			if (Records.empty() || !Records[Index]) return;
			PSOPrecacheValidation::Observe(Records[Index], Pipeline.GetStateObservation());
			Records[Index].reset();
		}

		~FMaterialPSOValidationBatch()
		{
			for (const auto& Record : Records)
				if (Record) PSOPrecacheValidation::Withdraw(Record);
		}
	};
#endif

	struct FMaterialPSOPrecacheWork
	{
		uint64 Id = 0, ShaderGeneration = 0;
		// Only pending work holds a strong reference. A terminal observer can still
		// identify the same live resource without keeping it or its shaders alive.
		std::atomic<std::weak_ptr<const FMaterial>> Material;
		auto IsMaterialCurrent() const -> bool { return !Material.load().expired(); }
		FMaterialPSOPrecacheParams Params;
		std::shared_ptr<const std::atomic<uint64>> PreparationConfigVersion;
		auto IsPreparationConfigCurrent() const -> bool
		{
			const auto Version = PreparationConfigVersion ? PreparationConfigVersion->load() : 0;
			return !Version || Version == Params.PreparationConfig.Version;
		}
		auto IsCurrent() const -> bool
		{
			return Phase != EPSOPhase::Retired && IsPreparationConfigCurrent()
				&& (!Id || (IsMaterialCurrent() && ShaderGeneration == GetShaderReloadGeneration()));
		}
		std::vector<std::shared_ptr<FPipelineState>> RequiredPipelines;
		std::atomic<EPSOPhase> Phase = EPSOPhase::Pending;
		std::mutex ObserversMutex;
		std::vector<std::weak_ptr<FMaterialPSOPrecacheObserver>> Observers;
		auto Notify() -> void;
		TAtomicSharedPtr<const std::string> Failure;
		auto GetState() const -> EMaterialPSOPrecacheState
		{
			const auto CurrentPhase = Phase.load();
			if (Failure.Load()) return EMaterialPSOPrecacheState::Failed;
			if (!IsCurrent()) return EMaterialPSOPrecacheState::Stale;
			if (CurrentPhase == EPSOPhase::Completed) return EMaterialPSOPrecacheState::Ready;
			return EMaterialPSOPrecacheState::Pending;
		}
		auto GetProgress() const -> FMaterialPSOPrecacheProgress
		{
			const auto Status = GetState();
			return {Status, Pipelines.load(), Pending.load(), Failed.load(), Status == EMaterialPSOPrecacheState::Ready};
		}
		std::atomic<uint32> Pipelines = 0, Pending = 0, Failed = 0;
		std::atomic<EPSOPrecachePriority> Priority = EPSOPrecachePriority::Medium;
		auto ReleaseInputs() -> void
		{
			RequiredPipelines.clear();
			Params.Material.reset();
		}
		auto Retire() -> void
		{
			Phase = EPSOPhase::Retired;
			ReleaseInputs();
		}
		auto Fail(std::string Error) -> void
		{
			Failure.Store(std::make_shared<const std::string>(std::move(Error)));
			Phase = EPSOPhase::Completed;
		}
	};
	struct FMaterialPSOPrecacheObserver
	{
		std::shared_ptr<FMaterialPSOPrecacheWork> Work;
		std::atomic<EMaterialPSOPrecacheState> Override = EMaterialPSOPrecacheState::Pending;
		std::mutex Mutex;
		std::vector<std::weak_ptr<const FMaterialPSOPrecacheNotification>> Notifications;
		auto Notify() -> void;
	};
	struct FMaterialPSOPrecacheNotification { std::function<void()> Changed; };
	auto FMaterialPSOPrecacheObserver::Notify() -> void
	{
		std::vector<FMaterialPSOPrecacheSubscription> Active;
		{
			std::lock_guard Lock(Mutex);
			std::erase_if(Notifications, [&](const auto& Weak) {
				if (auto Item = Weak.lock()) { Active.push_back(std::move(Item)); return false; }
				return true;
			});
		}
		for (const auto& Item : Active) if (Item->Changed) Item->Changed();
	}
	auto FMaterialPSOPrecacheWork::Notify() -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheObserver>> Active;
		{
			std::lock_guard Lock(ObserversMutex);
			std::erase_if(Observers, [&](const auto& Weak) {
				if (auto Item = Weak.lock()) { Active.push_back(std::move(Item)); return false; }
				return true;
			});
		}
		for (const auto& Item : Active) Item->Notify();
	}
	// Prune on growth, leaving room even when only a few observers expired.
	template<class T>
	static auto AppendWeak(std::vector<std::weak_ptr<T>>& Entries, const std::shared_ptr<T>& Entry) -> void
	{
		if (Entries.size() == Entries.capacity())
		{
			std::erase_if(Entries, [](const auto& Weak) { return Weak.expired(); });
			Entries.reserve(Entries.size() * 2 + 1);
		}
		Entries.push_back(Entry);
	}
	static auto AttachWork(const std::shared_ptr<FMaterialPSOPrecacheObserver>& Observer,
		std::shared_ptr<FMaterialPSOPrecacheWork> Work) -> void
	{
		Observer->Work = std::move(Work);
		std::lock_guard Lock(Observer->Work->ObserversMutex);
		AppendWeak(Observer->Work->Observers, Observer);
	}
	auto FMaterial::ReleasePSOPrecacheData() -> void
	{
		// Unlink the entire set before callbacks can submit new requests.
		auto Requests = std::exchange(PrecachedPSORequests, {});
		for (const auto& Weak : Requests)
			if (auto Work = Weak.lock()) Work->Material.store({});
		for (const auto& Weak : Requests)
			if (auto Work = Weak.lock(); Work && Work->Phase != EPSOPhase::Retired) Work->Notify();
	}
	struct FMaterialPSORequestManager::FState
	{
		std::mutex Mutex;
		std::unordered_multimap<size_t, std::weak_ptr<FMaterialPSOPrecacheWork>> Entries;
		static constexpr size_t MinPruneInterval = 256;
		size_t UntilPrune = MinPruneInterval;
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Pending;
		bool Closed = false;
		std::shared_ptr<std::atomic<uint64>> PreparationConfigVersion = std::make_shared<std::atomic<uint64>>(0);
	};

	auto FMaterialPSOPrecacheRequestID::Rejected(std::string Error) -> FMaterialPSOPrecacheRequestID
	{
		FMaterialPSOPrecacheRequestID Result;
		Result.Observer = std::make_shared<FMaterialPSOPrecacheObserver>();
		AttachWork(Result.Observer, std::make_shared<FMaterialPSOPrecacheWork>());
		Result.Observer->Work->Fail(std::move(Error));
		return Result;
	}
	auto FMaterialPSOPrecacheRequestID::GetValue() const -> uint64 { return Observer ? Observer->Work->Id : 0; }
	auto FMaterialPSOPrecacheRequestID::IsCurrent() const -> bool
	{
		return Observer && Observer->Override == EMaterialPSOPrecacheState::Pending
			&& Observer->Work->IsCurrent();
	}
	auto FMaterialPSOPrecacheRequestID::GetProgress() const -> FMaterialPSOPrecacheProgress
	{
		if (!Observer) return {};
		auto Progress = Observer->Work->GetProgress();
		const auto Override = Observer->Override.load();
		if (Progress.State != EMaterialPSOPrecacheState::Failed && Override != EMaterialPSOPrecacheState::Pending)
		{
			Progress.State = Override;
			Progress.bRequiredReady = false;
		}
		return Progress;
	}
	auto FMaterialPSOPrecacheRequestID::GetDiagnostic() const -> std::string
	{
		if (!Observer) return "No material PSO request.";
		const auto Error = Observer->Work->Failure.Load();
		return Error ? *Error : std::string{};
	}
	auto FMaterialPSOPrecacheRequestID::Cancel() const -> void
	{
		if (Observer && Observer->Override.exchange(EMaterialPSOPrecacheState::Canceled) != EMaterialPSOPrecacheState::Canceled) Observer->Notify();
	}
	auto FMaterialPSOPrecacheRequestID::GetPriority() const -> EPSOPrecachePriority
	{ return Observer ? Observer->Work->Priority.load() : EPSOPrecachePriority::NotSet; }
	auto FMaterialPSOPrecacheRequestID::BoostPriority(EPSOPrecachePriority Priority) const -> void
	{
		if (!Observer || Priority >= EPSOPrecachePriority::Num
			|| GetProgress().State != EMaterialPSOPrecacheState::Pending) return;
		auto Current = Observer->Work->Priority.load();
		while (Current < Priority && !Observer->Work->Priority.compare_exchange_weak(Current, Priority)) {}
	}
	auto FMaterialPSOPrecacheRequestID::Subscribe(std::function<void()> Changed) const -> FMaterialPSOPrecacheSubscription
	{
		if (!Observer || !Changed) return {};
		auto Subscription = std::make_shared<FMaterialPSOPrecacheNotification>(std::move(Changed));
		{ std::lock_guard Lock(Observer->Mutex); AppendWeak<const FMaterialPSOPrecacheNotification>(Observer->Notifications, Subscription); }
		// Subscription races with completion are covered by an immediate observation.
		Subscription->Changed();
		return Subscription;
	}

	FMaterialPSORequestManager::FMaterialPSORequestManager() : State(std::make_unique<FState>()) {}
	FMaterialPSORequestManager::~FMaterialPSORequestManager() { Close(); }
	static auto SubmitMaterialPSOs(FMaterialPSOPrecacheWork& Work, FPSOPrecacheDataArray& Initializers) -> void
	{
		Work.Pipelines = uint32(Initializers.size());
#if PSO_PRECACHING_VALIDATE
		FMaterialPSOValidationBatch Validation;
		Validation.Track(Initializers);
#endif
		std::optional<std::string> RequiredError;
		// Preserve validation indices and avoid moving owned RHI inputs to sort the batch.
		for (const bool Required : {true, false})
		for (size_t Index = 0; Index < Initializers.size(); ++Index) {
			const auto& Data = Initializers[Index];
			if (Data.bRequired != Required) continue;
			std::string Error;
			if (Data.Priority >= EPSOPrecachePriority::Num) Error = "Invalid PSO precache initializer or priority.";
			else {
				const auto Priority = Data.bRequired ? std::max(Data.Priority, Work.Priority.load()) : EPSOPrecachePriority::Low;
				std::shared_ptr<FPipelineState> Pipeline;
				if (Data.GetType() == FPSOPrecacheData::EType::Graphics)
					Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Data.GetGraphicsInitializer(), "MaterialPSOPrecache", Priority);
				else
					Pipeline = PipelineStateCache::PrecacheComputePipelineState(Data.GetComputeInitializer(), "MaterialPSOPrecache", Priority);
				if (Pipeline) {
#if PSO_PRECACHING_VALIDATE
					Validation.Admit(Index, *Pipeline);
#endif
					if (Data.bRequired) Work.RequiredPipelines.push_back(std::move(Pipeline));
					continue;
				}
				// Full validation belongs to RHI. Only diagnose rejected descriptions here.
				Error = Data.IsValid() ? "Material PSO pipeline admission failed." : "Invalid PSO precache initializer or priority.";
			}
			if (Data.bRequired) {
				if (!RequiredError) RequiredError = std::move(Error);
			} else DURIN_WARN("Optional PSO admission failed: {}", Error);
		}
		if (RequiredError) Work.Fail(std::move(*RequiredError));
	}
	static auto PollRequiredPipelines(FMaterialPSOPrecacheWork& Work) -> void
	{
		uint32 Failed = Work.Failed.load();
		std::erase_if(Work.RequiredPipelines, [&](const auto& Pipeline) {
			Pipeline->BoostPriority(Work.Priority.load());
			const auto Status = Pipeline->GetState();
			if (Status == ERHIPipelineState::Pending) return false;
			if (Status != ERHIPipelineState::Ready) ++Failed;
			return true;
		});
		Work.Failed = Failed;
		Work.Pending = uint32(Work.RequiredPipelines.size());
		if (Work.RequiredPipelines.empty()) {
			if (Failed) Work.Fail("One or more required material PSOs failed.");
			else Work.Phase = EPSOPhase::Completed;
		}
	}

	auto FMaterialPSORequestManager::PrecachePSOs(FMaterialPSOPrecacheParams Params,
		const FMaterialPSOCollector& Collect) -> FMaterialPSOPrecacheRequestID
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Elements = Params.VertexFactoryData.GetVertexElements();
		const auto& Options = Params.PrecachePSOParams;
		if (!Elements || Params.FeatureLevel > ERHIFeatureLevel::SM6 || Params.Priority >= EPSOPrecachePriority::Num
			|| (Params.PreparationConfig.Version && Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
			|| Options.Topology >= FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count)
			return FMaterialPSOPrecacheRequestID::Rejected("Invalid material PSO precache parameters or unsupported Vertex Factory.");
		if (!Params.Material || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel
			|| !Params.Material->GetGameThreadShaderMap())
			return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request requires a matching accepted resource.");
		const auto Generation = GetShaderReloadGeneration();
		// Freeze the factory layout once. Priority is a property of the shared work.
		Params.VertexFactoryData.CustomDefaultVertexElements = *Elements;
		size_t Hash = FVertexDeclarationElementListHasher{}(*Elements);
		const auto Combine = [&](size_t Value) { Hash ^= Value + 0x9e3779b9u + (Hash << 6) + (Hash >> 2); };
		Combine(std::hash<const FMaterial*>{}(Params.Material.get()));
		Combine(std::hash<const FVertexFactoryType*>{}(Params.VertexFactoryData.VertexFactoryType));
		Combine(Generation);
		Combine(Params.PreparationConfig.Version);
		Combine(static_cast<size_t>(Options.Topology));
		Combine(size_t(Options.bWireframe) | Options.bOrientationChanging << 1
			| Options.Participation.bCastShadow << 2 | Options.Participation.bRenderInMainPass << 3);
		std::unique_lock Lock(State->Mutex);
		if (State->Closed) return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request manager is closed.");
		FMaterialPSOPrecacheRequestID Result;
		Result.Observer = std::make_shared<FMaterialPSOPrecacheObserver>();
		if (!State->UntilPrune)
		{
			std::erase_if(State->Entries, [](const auto& Pair) { return Pair.second.expired(); });
			State->UntilPrune = std::max(FState::MinPruneInterval, State->Entries.size());
		}
		if (const auto Version = State->PreparationConfigVersion->load(); Version && Version != Params.PreparationConfig.Version)
			return FMaterialPSOPrecacheRequestID::Rejected("Material PSO preparation configuration is stale.");
		const auto [Begin, End] = State->Entries.equal_range(Hash);
		for (auto It = Begin; It != End; ++It)
			if (const auto Entry = It->second.lock(); Entry && Entry->Phase != EPSOPhase::Retired && Entry->ShaderGeneration == Generation
				&& Entry->Material.load().lock() == Params.Material && Entry->Params.FeatureLevel == Params.FeatureLevel
				&& Entry->Params.PreparationConfig == Params.PreparationConfig
				&& Entry->Params.PrecachePSOParams == Options
				&& Entry->Params.VertexFactoryData == Params.VertexFactoryData)
			{
				AttachWork(Result.Observer, Entry);
				Result.BoostPriority(Params.Priority);
				return Result;
			}
		auto Work = std::make_shared<FMaterialPSOPrecacheWork>();
		Work->Id = AllocateMaterialPSORequestId();
		if (!Work->Id) return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request identity exhausted.");
		Work->ShaderGeneration = Generation;
		Work->Material = Params.Material;
		AppendWeak(Params.Material->PrecachedPSORequests, Work);
		Work->PreparationConfigVersion = State->PreparationConfigVersion;
		Work->Priority = Params.Priority;
		Work->Params = Params;
		State->Entries.emplace(Hash, Work);
		--State->UntilPrune;
		AttachWork(Result.Observer, Work);
		Lock.unlock();

		// Collectors can reenter admission or invalidate the manager. Keep their
		// inputs local and expose no partial batch to the render thread.
		FPSOPrecacheDataArray Initializers;
		try {
			auto Collected = Collect(Params, Initializers);
			Lock.lock();
			if (Work->Phase == EPSOPhase::Retired) return Result;
			if (!Result.IsCurrent()) Work->Retire();
			else if (!Collected) Work->Fail(std::move(Collected.error()));
			else {
				// Serialize cache admission with device invalidation. Native compilation
				// runs asynchronously and is never waited on under the manager lock.
				SubmitMaterialPSOs(*Work, Initializers);
				if (Work->Phase == EPSOPhase::Pending) PollRequiredPipelines(*Work);
			}
		} catch (const std::exception& Exception) {
			if (!Lock.owns_lock()) Lock.lock();
			if (Work->Phase == EPSOPhase::Retired) return Result;
			if (!Result.IsCurrent()) Work->Retire();
			else Work->Fail(Exception.what());
		}
		if (Work->Phase == EPSOPhase::Pending) State->Pending.push_back(Work);
		else if (Work->Phase == EPSOPhase::Completed) Work->ReleaseInputs();
		Lock.unlock();
		Work->Notify();
		return Result;
	}

	auto FMaterialPSORequestManager::Pump() -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Changed;
		{
			std::lock_guard Lock(State->Mutex);
			std::erase_if(State->Pending, [&](const auto& Work) {
				const auto Before = Work->GetProgress();
				bool Observed;
				{
					std::lock_guard ObserverLock(Work->ObserversMutex);
					Observed = std::ranges::any_of(Work->Observers, [](const auto& Weak) {
						const auto Observer = Weak.lock();
						return Observer && Observer->Override == EMaterialPSOPrecacheState::Pending;
					});
				}
				if (!Observed || !Work->IsCurrent()) Work->Retire();
				else PollRequiredPipelines(*Work);
				if (Work->Phase == EPSOPhase::Retired || Before != Work->GetProgress()) Changed.push_back(Work);
				if (Work->Phase == EPSOPhase::Pending) return false;
				if (Work->Phase == EPSOPhase::Completed) Work->ReleaseInputs();
				return true;
			});
		}
		for (const auto& Work : Changed) Work->Notify();
	}
	auto FMaterialPSORequestManager::GetPendingRequestCount() const -> size_t
	{
		std::lock_guard Lock(State->Mutex);
		return State->Pending.size();
	}
	auto FMaterialPSORequestManager::Invalidate() -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Retired;
		{
			std::lock_guard Lock(State->Mutex);
			for (const auto& Pair : State->Entries) if (auto Entry = Pair.second.lock()) Retired.push_back(std::move(Entry));
			State->Entries.clear();
			State->UntilPrune = FState::MinPruneInterval;
			State->Pending.clear();
			for (const auto& Entry : Retired) Entry->Retire();
		}
		for (const auto& Entry : Retired) Entry->Notify();
	}
	auto FMaterialPSORequestManager::SetPreparationConfigVersion(uint64 Version) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		require(Version && Version >= State->PreparationConfigVersion->load());
		State->PreparationConfigVersion->store(Version);
	}
	auto FMaterialPSORequestManager::InvalidateOutdatedPreparationConfigs() -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Retired;
		{
			std::lock_guard Lock(State->Mutex);
			std::erase_if(State->Entries, [&](const auto& Pair) {
				const auto Work = Pair.second.lock();
				if (!Work) return true;
				if (Work->IsPreparationConfigCurrent()) return false;
				Retired.push_back(Work);
				return true;
			});
			std::erase_if(State->Pending, [](const auto& Work) { return !Work->IsPreparationConfigCurrent(); });
			for (const auto& Entry : Retired) Entry->Retire();
		}
		for (const auto& Entry : Retired) Entry->Notify();
	}

	auto FMaterialPSORequestManager::Close() -> void
	{
		{ std::lock_guard Lock(State->Mutex); State->Closed = true; }
		Invalidate();
	}
}
