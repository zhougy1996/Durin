#include "PSOPrecacheMaterial.h"
#include "RenderResourcePreparation.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "Templates/AtomicSharedPtr.h"

#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialShaderMap.h"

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
	enum class EPSOPhase : uint8 { Queued, Collecting, Compiling, Completed, Canceled, Retired };
	struct FSubmittedMaterialPSO
	{
		bool bAdmitted = false;
		std::shared_ptr<PSOPrecacheValidation::FRecord> Validation;
		FSubmittedMaterialPSO() = default;
		FSubmittedMaterialPSO(FSubmittedMaterialPSO&&) noexcept = default;
		auto operator=(FSubmittedMaterialPSO&&) noexcept -> FSubmittedMaterialPSO& = default;
		~FSubmittedMaterialPSO() { if (!bAdmitted) PSOPrecacheValidation::Withdraw(Validation); }
	};

	struct FMaterialPSOPrecacheWork
	{
		uint64 Id = 0, ShaderGeneration = 0;
		std::optional<std::string> Target;
		FMaterialPSOPrecacheParams Params;
		std::shared_ptr<const std::atomic<uint64>> PreparationConfigVersion;
		auto IsPreparationConfigCurrent() const -> bool
		{
			const auto Version = PreparationConfigVersion ? PreparationConfigVersion->load() : 0;
			return !Version || Version == Params.PreparationConfig.Version;
		}
		FVertexDeclarationElementList Elements{};
		std::shared_ptr<FMaterialPSOCollectionResources> Resources;
		std::vector<std::shared_ptr<FPipelineState>> RequiredPipelines;
		std::atomic<EPSOPhase> Phase = EPSOPhase::Queued;
		std::mutex ObserversMutex;
		std::vector<std::weak_ptr<FMaterialPSOPrecacheObserver>> Observers;
		auto Notify() -> void;
		TAtomicSharedPtr<const std::string> Failure;
		auto GetState() const -> EMaterialPSOPrecacheState
		{
			const auto CurrentPhase = Phase.load();
			if (Failure.Load()) return EMaterialPSOPrecacheState::Failed;
			if (CurrentPhase == EPSOPhase::Retired || !IsPreparationConfigCurrent()) return EMaterialPSOPrecacheState::Stale;
			if (CurrentPhase == EPSOPhase::Canceled) return EMaterialPSOPrecacheState::Canceled;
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
		EPSOPrecachePriority ScheduledPriority = EPSOPrecachePriority::Medium;
		auto Retire() -> void
		{
			Phase = EPSOPhase::Retired;
			Resources.reset();
			RequiredPipelines.clear();
			Params.ShaderMap.reset();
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
	static auto AttachWork(const std::shared_ptr<FMaterialPSOPrecacheObserver>& Observer,
		std::shared_ptr<FMaterialPSOPrecacheWork> Work) -> void
	{
		Observer->Work = std::move(Work);
		std::lock_guard Lock(Observer->Work->ObserversMutex);
		Observer->Work->Observers.push_back(Observer);
	}
	struct FMaterialPSOPrecacheOwner::FState { std::vector<std::weak_ptr<FMaterialPSOPrecacheObserver>> Observers; };
	FMaterialPSOPrecacheOwner::FMaterialPSOPrecacheOwner() : State(std::make_unique<FState>()) {}
	FMaterialPSOPrecacheOwner::~FMaterialPSOPrecacheOwner() { Invalidate(); }
	auto FMaterialPSOPrecacheOwner::Observe(const FMaterialPSOPrecacheRequestID& Request) -> FMaterialPSOPrecacheRequestID
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!Request.Observer) return {};
		FMaterialPSOPrecacheRequestID Result;
		Result.Observer = std::make_shared<FMaterialPSOPrecacheObserver>();
		AttachWork(Result.Observer, Request.Observer->Work);
		std::erase_if(State->Observers, [](const auto& Weak) { return Weak.expired(); });
		State->Observers.push_back(Result.Observer);
		return Result;
	}
	auto FMaterialPSOPrecacheOwner::Invalidate() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto Observers = std::exchange(State->Observers, {});
		for (const auto& Weak : Observers) if (auto Observer = Weak.lock())
		{
			auto Expected = EMaterialPSOPrecacheState::Pending;
			if (Observer->Override.compare_exchange_strong(Expected, EMaterialPSOPrecacheState::Stale)) Observer->Notify();
		}
	}
	struct FMaterialPSORequestManager::FState
	{
		std::mutex Mutex;
		std::vector<std::weak_ptr<FMaterialPSOPrecacheWork>> Entries;
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Pending;
		bool Closed = false;
		FMaterialPSOSubmitter Submitter;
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
			&& Observer->Work->Phase != EPSOPhase::Canceled
			&& Observer->Work->Phase != EPSOPhase::Retired
			&& Observer->Work->IsPreparationConfigCurrent()
			&& (!Observer->Work->Id || Observer->Work->ShaderGeneration == GetShaderReloadGeneration());
	}
	auto FMaterialPSOPrecacheRequestID::GetProgress() const -> FMaterialPSOPrecacheProgress
	{
		if (!Observer) return {};
		const auto& Work = *Observer->Work;
		auto Status = Work.GetState();
		if (Status != EMaterialPSOPrecacheState::Failed)
		{
			if (const auto Override = Observer->Override.load(); Override != EMaterialPSOPrecacheState::Pending) Status = Override;
			else if (Work.Id && Work.ShaderGeneration != GetShaderReloadGeneration()) Status = EMaterialPSOPrecacheState::Stale;
		}
		return {Status, Work.Pipelines.load(), Work.Pending.load(), Work.Failed.load(),
			IsCurrent() && Status == EMaterialPSOPrecacheState::Ready};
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
		{ std::lock_guard Lock(Observer->Mutex); Observer->Notifications.push_back(Subscription); }
		// Subscription races with completion are covered by an immediate observation.
		Subscription->Changed();
		return Subscription;
	}

	FMaterialPSORequestManager::FMaterialPSORequestManager(FMaterialPSOSubmitter Submitter)
		: State(std::make_unique<FState>())
	{
		State->Submitter = Submitter ? std::move(Submitter) : FMaterialPSOSubmitter{
			[](const FPSOPrecacheData& Data) -> std::shared_ptr<FPipelineState> {
				if (Data.GetType() == FPSOPrecacheData::EType::Graphics)
					return PipelineStateCache::PrecacheGraphicsPipelineState(Data.GetGraphicsInitializer(), "MaterialPSOPrecache", Data.Priority);
				return PipelineStateCache::PrecacheComputePipelineState(Data.GetComputeInitializer(), "MaterialPSOPrecache", Data.Priority);
			}};
	}
	FMaterialPSORequestManager::~FMaterialPSORequestManager() { Close(); }
	auto FMaterialPSORequestManager::PrecachePSOs(FMaterialPSOPrecacheParams Params) -> FMaterialPSOPrecacheRequestID
	{
		const auto Elements = Params.VertexFactoryData.GetVertexElements();
		const auto& Options = Params.PrecachePSOParams;
		if (!Elements || Params.FeatureLevel > ERHIFeatureLevel::SM6 || Params.Priority >= EPSOPrecachePriority::Num
			|| (Params.PreparationConfig.Version && Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
			|| Options.Topology >= FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count
			|| !std::isfinite(Params.Material.ShaderMap.OpacityMaskThreshold))
			return FMaterialPSOPrecacheRequestID::Rejected("Invalid material PSO precache parameters or unsupported Vertex Factory.");
		if (Params.ShaderMap)
		{
			if (Params.ShaderMap->GetCompilationOutput().FeatureLevel != Params.FeatureLevel
				|| Params.ShaderMap->ShaderMapId != Params.Material.ShaderMap.ProgramIdentity
				|| Params.ShaderMap->GetUniformExpressionSet().Layout.Identity != Params.Material.ShaderMap.RenderLayout)
				return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request requires a matching accepted program.");
		}
		const auto Generation = GetShaderReloadGeneration();
		std::lock_guard Lock(State->Mutex);
		if (State->Closed) return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request manager is closed.");
		FMaterialPSOPrecacheRequestID Result;
		Result.Observer = std::make_shared<FMaterialPSOPrecacheObserver>();
		std::erase_if(State->Entries, [](const auto& Entry) { return Entry.expired(); });
		const auto Target = Params.ShaderMap ? std::optional{Params.ShaderMap->Target} : std::nullopt;
		if (const auto Version = State->PreparationConfigVersion->load(); Version && Version != Params.PreparationConfig.Version)
			return FMaterialPSOPrecacheRequestID::Rejected("Material PSO preparation configuration is stale.");
		for (const auto& Weak : State->Entries)
			if (const auto Entry = Weak.lock(); Entry && Entry->Phase != EPSOPhase::Canceled && Entry->Phase != EPSOPhase::Retired && Entry->ShaderGeneration == Generation
				&& Entry->Params.Material == Params.Material && Entry->Params.FeatureLevel == Params.FeatureLevel
				&& Entry->Params.PreparationConfig == Params.PreparationConfig
				&& Entry->Params.PrecachePSOParams == Options
				&& Entry->Params.VertexFactoryData.VertexFactoryType == Params.VertexFactoryData.VertexFactoryType
				&& Entry->Target == Target
				&& Entry->Elements == *Elements)
			{
				AttachWork(Result.Observer, Entry);
				Result.BoostPriority(Params.Priority);
				return Result;
			}
		auto Work = std::make_shared<FMaterialPSOPrecacheWork>();
		Work->Id = AllocateMaterialPSORequestId();
		if (!Work->Id) return FMaterialPSOPrecacheRequestID::Rejected("Material PSO request identity exhausted.");
		Work->ShaderGeneration = Generation; Work->Target = Target;
		Work->PreparationConfigVersion = State->PreparationConfigVersion;
		Work->Priority = Params.Priority;
		Work->Params = std::move(Params); Work->Elements = *Elements;
		State->Entries.push_back(Work);
		State->Pending.push_back(Work);
		AttachWork(Result.Observer, std::move(Work));
		return Result;
	}
	static auto SubmitMaterialPSOs(FMaterialPSOPrecacheWork& Work, FPSOPrecacheDataArray& Initializers, const FMaterialPSOSubmitter& Submitter) -> void
	{
		Work.Pipelines = uint32(Initializers.size());
		std::vector<FSubmittedMaterialPSO> Slots(Initializers.size());
		for (size_t Index = 0; Index < Slots.size(); ++Index)
			Slots[Index].Validation = PSOPrecacheValidation::Track(Initializers[Index]);
		std::optional<std::string> RequiredError;
		for (size_t Index = 0; Index < Initializers.size(); ++Index) {
			auto& Data = Initializers[Index];
			auto& Slot = Slots[Index];
			std::string Error;
			try {
				if (!Data.IsValid()) Error = "Invalid PSO precache initializer or priority.";
				else {
					Data.Priority = Data.bRequired ? std::max(Data.Priority, Work.Priority.load()) : EPSOPrecachePriority::Low;
					auto Pipeline = Submitter(Data);
					if (Work.GetState() != EMaterialPSOPrecacheState::Pending) break;
					if (Pipeline) {
						Pipeline->BoostPriority(Data.Priority);
						PSOPrecacheValidation::Observe(Slot.Validation, Pipeline->GetStateObservation());
						Slot.bAdmitted = true;
						if (Data.bRequired) Work.RequiredPipelines.push_back(std::move(Pipeline));
						continue;
					}
					Error = "Material PSO pipeline admission failed.";
				}
			} catch (const std::exception& Exception) { Error = Exception.what(); }
			if (Work.GetState() != EMaterialPSOPrecacheState::Pending) break;
			if (Data.bRequired) {
				if (!RequiredError) RequiredError = std::move(Error);
			} else DURIN_WARN("Optional PSO admission failed: {}", Error);
		}
		if (RequiredError && Work.GetState() == EMaterialPSOPrecacheState::Pending) Work.Fail(std::move(*RequiredError));
	}
	auto FMaterialPSORequestManager::Pump(const FMaterialPSOCollector& Collector, const FMaterialPSOPrerequisites& Prepare) -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Entries;
		{
			std::lock_guard Lock(State->Mutex);
			std::erase_if(State->Pending, [](const auto& Entry) { return Entry.use_count() == 1; });
			Entries = State->Pending;
		}
		std::vector<FMaterialPSOPrecacheProgress> Before;
		for (const auto& Work : Entries) {
			Work->ScheduledPriority = Work->Priority.load();
		}
		std::stable_sort(Entries.begin(), Entries.end(), [](const auto& A, const auto& B) {
			return A->ScheduledPriority > B->ScheduledPriority;
		});
		for (const auto& Work : Entries) {
			Before.push_back(Work->GetProgress());
			if (Work->ShaderGeneration != GetShaderReloadGeneration() || !Work->IsPreparationConfigCurrent()) Work->Retire();
		}
		size_t Active = std::ranges::count_if(Entries, [](const auto& Work) { return Work->Phase == EPSOPhase::Collecting; });
		for (const auto& Work : Entries)
			for (const auto& Pipeline : Work->RequiredPipelines) Pipeline->BoostPriority(Work->Priority.load());
		for (auto& Work : Entries) {
			if (Work->GetState() != EMaterialPSOPrecacheState::Pending) continue;
			if (Work->Phase == EPSOPhase::Queued) {
				if (Active >= MaximumActiveCollections) continue;
				Work->Phase = EPSOPhase::Collecting;
				++Active;
			}
			if (Work->Phase == EPSOPhase::Collecting) {
				try {
					auto Resources = Work->Resources;
					const auto Prepared = Prepare ? Prepare(Work->Params, Resources) : FPSOCollectorResult{EPSOCollectorPreparation::Ready};
					if (Work->GetState() != EMaterialPSOPrecacheState::Pending) { --Active; continue; }
					if (Prepared.Status == EPSOCollectorPreparation::Pending) { Work->Resources = std::move(Resources); continue; }
					if (Prepared.Status == EPSOCollectorPreparation::Canceled) Work->Phase = EPSOPhase::Canceled;
					else if (Prepared.Status == EPSOCollectorPreparation::Failed) Work->Fail(Prepared.Error);
					else {
						auto Initializers = Collector(Work->Params, Resources);
						if (Work->GetState() != EMaterialPSOPrecacheState::Pending) { --Active; continue; }
						Work->Resources.reset();
						Work->Phase = EPSOPhase::Compiling;
						SubmitMaterialPSOs(*Work, Initializers, State->Submitter);
					}
				} catch (const std::exception& Exception) {
					if (Work->GetState() == EMaterialPSOPrecacheState::Pending) Work->Fail(Exception.what());
				}
				--Active;
			}
			if (Work->Phase != EPSOPhase::Compiling) continue;
			uint32 Failed = Work->Failed.load();
			std::erase_if(Work->RequiredPipelines, [&](const auto& Pipeline) {
				const auto Status = Pipeline->GetState();
				if (Status == ERHIPipelineState::Pending) return false;
				if (Status != ERHIPipelineState::Ready) ++Failed;
				return true;
			});
			Work->Failed = Failed;
			Work->Pending = uint32(Work->RequiredPipelines.size());
			if (Work->RequiredPipelines.empty()) {
				if (Failed) Work->Fail("One or more required material PSOs failed.");
				else Work->Phase = EPSOPhase::Completed;
			}
		}
		for (size_t Index = 0; Index < Entries.size(); ++Index) if (Before[Index] != Entries[Index]->GetProgress()) Entries[Index]->Notify();

		// Terminal observations retain only identity and progress, never native PSOs
		// or shader preparation resources. Release on the resource-owning thread.
		std::lock_guard Lock(State->Mutex);
		std::erase_if(State->Pending, [](auto& Work) {
			if (Work->GetState() == EMaterialPSOPrecacheState::Pending) return false;
			Work->Resources.reset(); Work->RequiredPipelines.clear(); Work->Params.ShaderMap.reset();
			return true;
		});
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
			for (const auto& Weak : State->Entries) if (auto Entry = Weak.lock()) Retired.push_back(std::move(Entry));
			State->Entries.clear(); State->Pending.clear();
		}
		for (const auto& Entry : Retired) { Entry->Retire(); Entry->Notify(); }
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
			std::erase_if(State->Entries, [&](const auto& Weak) {
				const auto Work = Weak.lock();
				if (!Work) return true;
				if (Work->IsPreparationConfigCurrent()) return false;
				Retired.push_back(Work);
				return true;
			});
			std::erase_if(State->Pending, [](const auto& Work) { return !Work->IsPreparationConfigCurrent(); });
		}
		for (const auto& Entry : Retired) { Entry->Retire(); Entry->Notify(); }
	}

	auto FMaterialPSORequestManager::Close() -> void
	{
		{ std::lock_guard Lock(State->Mutex); State->Closed = true; }
		Invalidate();
	}
}
