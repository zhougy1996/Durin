#include "PSOPrecacheMaterial.h"
#include "PSOPrecacheSubmission.h"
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
	// GT publishes settings before the corresponding RT cleanup runs.
	static std::atomic<uint64> PreparationConfigVersion = 0;
	enum class EPSOPhase : uint8 { Pending, Completed, Retired };

	struct FMaterialPSOPrecacheWork
	{
		FMaterialPSOPrecacheRequestID Id = 0;
		uint64 ShaderGeneration = 0, ConfigVersion = 0;
		auto IsPreparationConfigCurrent() const -> bool
		{
			const auto Version = PreparationConfigVersion.load();
			return !Version || Version == ConfigVersion;
		}
		auto IsCurrent() const -> bool
		{
			return Id && Phase != EPSOPhase::Retired && IsPreparationConfigCurrent()
				&& ShaderGeneration == GetShaderReloadGeneration();
		}
		std::atomic<EPSOPhase> Phase = EPSOPhase::Pending;
		std::mutex NotificationsMutex;
		std::vector<std::weak_ptr<const FMaterialPSOPrecacheNotification>> Notifications;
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
		auto Fail(std::string Error) -> void
		{
			Failure.Store(std::make_shared<const std::string>(std::move(Error)));
			Phase = EPSOPhase::Completed;
		}
	};
	struct FMaterialPSOPrecacheNotification { std::function<void()> Changed; };
	auto FMaterialPSOPrecacheWork::Notify() -> void
	{
		std::vector<FMaterialPSOPrecacheSubscription> Active;
		{
			std::lock_guard Lock(NotificationsMutex);
			std::erase_if(Notifications, [&](const auto& Weak) {
				if (auto Item = Weak.lock()) { Active.push_back(std::move(Item)); return false; }
				return true;
			});
		}
		for (const auto& Item : Active) if (Item->Changed) Item->Changed();
	}

	// Only the GT owner can detach the resource. It removes all keys under
	// the manager mutex before relinquishing the asset's reference.
	struct FMaterialPSOKey
	{
		const FMaterial* Material;
		uint64 ShaderGeneration;
		ERHIFeatureLevel FeatureLevel;
		FSceneRenderPreparationConfig PreparationConfig;
		FPSOPrecacheVertexFactoryData VertexFactoryData;
		FPSOPrecacheParams Options;
		auto operator==(const FMaterialPSOKey&) const -> bool = default;
	};
	struct FMaterialPSOKeyHash
	{
		auto operator()(const FMaterialPSOKey& Key) const -> size_t
		{
			size_t Hash = FVertexDeclarationElementListHasher{}(*Key.VertexFactoryData.CustomDefaultVertexElements);
			const auto Combine = [&](size_t Value) { Hash ^= Value + 0x9e3779b9u + (Hash << 6) + (Hash >> 2); };
			Combine(std::hash<const FMaterial*>{}(Key.Material));
			Combine(std::hash<const FVertexFactoryType*>{}(Key.VertexFactoryData.VertexFactoryType));
			Combine(Key.ShaderGeneration);
			Combine(Key.PreparationConfig.Version);
			const auto& Options = Key.Options;
			Combine(static_cast<size_t>(Options.Topology));
			Combine(size_t(Options.bWireframe) | Options.bOrientationChanging << 1
				| Options.Participation.bCastShadow << 2 | Options.Participation.bRenderInMainPass << 3);
			return Hash;
		}
	};

	struct FMaterialPSOEntry
	{
		const FMaterialPSOKey* Key;
		size_t MaterialIndex;
		std::shared_ptr<FMaterialPSOPrecacheWork> Work;
		std::vector<FPSOPrecacheRequestResult> Active;
		std::vector<FPSOPrecacheRequestID> Cached;

		void Poll();
		void ReleaseCached()
		{
			// RHI only decrements and queues cleanup. It never calls back into Engine.
			for (const auto ID : Cached) PipelineStateCache::ReleasePrecachedPSO(ID);
			std::vector<FPSOPrecacheRequestID>().swap(Cached);
		}
		void Complete(std::optional<std::string> Error = {})
		{
			std::vector<FPSOPrecacheRequestResult>().swap(Active);
			if (Error)
			{
				ReleaseCached();
				Work->Fail(std::move(*Error));
			}
			else Work->Phase = EPSOPhase::Completed;
		}
	};

	struct FMaterialPSORequestManager::FState
	{
		std::mutex Mutex;
		// Map nodes survive rehash. All indexes and material ID lists share Mutex.
		std::unordered_map<FMaterialPSOKey, FMaterialPSOPrecacheRequestID, FMaterialPSOKeyHash> Keys;
		std::unordered_map<FMaterialPSOPrecacheRequestID, FMaterialPSOEntry> Entries;
		std::unordered_set<FMaterialPSOPrecacheRequestID> Pending;
		FMaterialPSOPrecacheRequestID NextId = 1;
		bool Closed = true;

		auto Retire(FMaterialPSOPrecacheRequestID Id) -> std::shared_ptr<FMaterialPSOPrecacheWork>
		{
			auto Node = Entries.extract(Id);
			auto& Entry = Node.mapped();
			Pending.erase(Id);
			// Swap-remove so a full clear stays linear for materials with many variants.
			auto& IDs = Entry.Key->Material->PrecachedPSORequestIDs;
			if (IDs.back() != Id)
			{
				IDs[Entry.MaterialIndex] = IDs.back();
				Entries.at(IDs.back()).MaterialIndex = Entry.MaterialIndex;
			}
			IDs.pop_back();
			Keys.erase(*Entry.Key);
			Entry.ReleaseCached();
			Entry.Work->Phase = EPSOPhase::Retired;
			return std::move(Entry.Work);
		}

		void Invalidate(bool OnlyOutdated)
		{
			std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Retired;
			{
				std::lock_guard Lock(Mutex);
				for (auto It = Entries.begin(); It != Entries.end();)
				{
					auto Candidate = It++;
					if (!OnlyOutdated || !Candidate->second.Work->IsPreparationConfigCurrent())
						Retired.push_back(Retire(Candidate->first));
				}
			}
			for (const auto& Work : Retired) Work->Notify();
		}
	};

	auto FMaterialPSORequestManager::ReleaseMaterial(FMaterial& Material, bool bNotify) -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Retired;
		{
			std::lock_guard Lock(State->Mutex);
			const auto& IDs = Material.PrecachedPSORequestIDs;
			while (!IDs.empty())
			{
				auto Work = State->Retire(IDs.back());
				if (bNotify) Retired.push_back(std::move(Work));
			}
		}
		for (const auto& Work : Retired) Work->Notify();
	}

	FMaterial::~FMaterial()
	{
		check(PrecachedPSORequestIDs.empty());
	}
	auto FMaterial::ReleasePSOPrecacheData(bool bNotify) -> void
	{
		FMaterialPSORequestManager::Get().ReleaseMaterial(*this, bNotify);
	}

	auto FMaterialPSOPrecacheRequest::Rejected(std::string Error) -> FMaterialPSOPrecacheRequest
	{
		FMaterialPSOPrecacheRequest Result;
		Result.Work = std::make_shared<FMaterialPSOPrecacheWork>();
		Result.Work->Fail(std::move(Error));
		return Result;
	}
	auto FMaterialPSOPrecacheRequest::GetValue() const -> FMaterialPSOPrecacheRequestID { return Work ? Work->Id : 0; }
	auto FMaterialPSOPrecacheRequest::IsCurrent() const -> bool
	{
		return Work && Work->IsCurrent();
	}
	auto FMaterialPSOPrecacheRequest::GetProgress() const -> FMaterialPSOPrecacheProgress
	{
		return Work ? Work->GetProgress() : FMaterialPSOPrecacheProgress{};
	}
	auto FMaterialPSOPrecacheRequest::GetDiagnostic() const -> std::string
	{
		if (!Work) return "No material PSO request.";
		const auto Error = Work->Failure.Load();
		return Error ? *Error : std::string{};
	}
	auto FMaterialPSOPrecacheRequest::GetPriority() const -> EPSOPrecachePriority
	{ return Work ? Work->Priority.load() : EPSOPrecachePriority::NotSet; }
	auto FMaterialPSOPrecacheRequest::BoostPriority(EPSOPrecachePriority Priority) const -> void
	{
		if (!Work || Priority >= EPSOPrecachePriority::Num
			|| GetProgress().State != EMaterialPSOPrecacheState::Pending) return;
		auto Current = Work->Priority.load();
		while (Current < Priority && !Work->Priority.compare_exchange_weak(Current, Priority)) {}
	}
	auto FMaterialPSOPrecacheRequest::Subscribe(std::function<void()> Changed) const -> FMaterialPSOPrecacheSubscription
	{
		if (!Work || !Changed) return {};
		auto Subscription = std::make_shared<FMaterialPSOPrecacheNotification>(std::move(Changed));
		{
			std::lock_guard Lock(Work->NotificationsMutex);
			auto& Entries = Work->Notifications;
			if (Entries.size() == Entries.capacity())
			{
				std::erase_if(Entries, [](const auto& Weak) { return Weak.expired(); });
				Entries.reserve(Entries.size() * 2 + 1);
			}
			Entries.push_back(Subscription);
		}
		// Subscription races with completion are covered by an immediate observation.
		Subscription->Changed();
		return Subscription;
	}

	FMaterialPSORequestManager::FMaterialPSORequestManager() : State(std::make_unique<FState>()) {}
	FMaterialPSORequestManager::~FMaterialPSORequestManager() = default;
	auto FMaterialPSORequestManager::Get() -> FMaterialPSORequestManager&
	{
		static FMaterialPSORequestManager Manager;
		return Manager;
	}
	auto FMaterialPSORequestManager::Open(uint64 ConfigVersion) -> void
	{
		std::lock_guard Lock(State->Mutex);
		require(State->Closed && State->Entries.empty());
		PreparationConfigVersion = ConfigVersion;
		State->Closed = false;
	}

	void FMaterialPSOEntry::Poll()
	{
		uint32 Failed = Work->Failed.load();
		std::erase_if(Active, [&](const auto& Pipeline) {
			const auto Status = Pipeline.GetState();
			if (Status == ERHIPipelineState::Pending)
			{
				PipelineStateCache::BoostPrecachePriority(Pipeline.RequestID, Work->Priority.load());
				return false;
			}
			if (Status != ERHIPipelineState::Ready) ++Failed;
			return true;
		});
		Work->Failed = Failed;
		Work->Pending = uint32(Active.size());
		if (!Active.empty()) return;
		if (Failed) Complete("One or more required material PSOs failed.");
		else Complete();
	}

	auto FMaterialPSORequestManager::PrecachePSOs(FMaterialPSOPrecacheParams Params,
		const FMaterialPSOCollector& Collect) -> FMaterialPSOPrecacheRequest
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Elements = Params.VertexFactoryData.GetVertexElements();
		const auto& Options = Params.PrecachePSOParams;
		if (!Elements || Params.FeatureLevel > ERHIFeatureLevel::SM6 || Params.Priority >= EPSOPrecachePriority::Num
			|| (Params.PreparationConfig.Version && Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
			|| Options.Topology >= FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count)
			return FMaterialPSOPrecacheRequest::Rejected("Invalid material PSO precache parameters or unsupported Vertex Factory.");
		if (!Params.Material || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel
			|| !Params.Material->GetGameThreadShaderMap())
			return FMaterialPSOPrecacheRequest::Rejected("Material PSO request requires a matching accepted resource.");
		const auto* Owner = Params.Material->GetMaterialInterface();
		if (!Owner || Owner->IsPendingKill()
			|| Owner->GetMaterialResource(Params.FeatureLevel, Params.Material->Configuration.Quality) != Params.Material.get())
			return FMaterialPSOPrecacheRequest::Rejected("Material PSO request requires an attached resource.");
		const auto Generation = GetShaderReloadGeneration();
		// Freeze the factory layout once. Priority is a property of the shared work.
		Params.VertexFactoryData.CustomDefaultVertexElements = *Elements;
		FMaterialPSOKey Key{Params.Material.get(), Generation, Params.FeatureLevel, Params.PreparationConfig,
			Params.VertexFactoryData, Options};
		std::unique_lock Lock(State->Mutex);
		if (State->Closed) return FMaterialPSOPrecacheRequest::Rejected("Material PSO request manager is closed.");
		FMaterialPSOPrecacheRequest Result;
		if (const auto Version = PreparationConfigVersion.load(); Version && Version != Params.PreparationConfig.Version)
			return FMaterialPSOPrecacheRequest::Rejected("Material PSO preparation configuration is stale.");
		if (auto It = State->Keys.find(Key); It != State->Keys.end())
		{
			Result.Work = State->Entries.at(It->second).Work;
			Result.BoostPriority(Params.Priority);
			return Result;
		}
		auto Work = std::make_shared<FMaterialPSOPrecacheWork>();
		require(State->NextId != 0);
		Work->Id = State->NextId++;
		Work->ShaderGeneration = Generation;
		Work->Priority = Params.Priority;
		Work->ConfigVersion = Params.PreparationConfig.Version;
		auto& IDs = Params.Material->PrecachedPSORequestIDs;
		const auto Inserted = State->Keys.emplace(std::move(Key), Work->Id).first;
		State->Entries.emplace(Work->Id, FMaterialPSOEntry{&Inserted->first, IDs.size(), Work});
		IDs.push_back(Work->Id);
		Result.Work = Work;
		Lock.unlock();

		// Collection can reenter and remove this entry. Look it up again under the lock.
		FPSOPrecacheDataArray Initializers;
		FPSOCollectorResult Collected;
		try { Collected = Collect(Params, Initializers); }
		catch (const std::exception& Error) { Collected = std::unexpected(Error.what()); }

		Lock.lock();
		auto It = State->Entries.find(Work->Id);
		if (It == State->Entries.end()) return Result;
		auto& Entry = It->second;
		try
		{
			if (!Collected) Entry.Complete(std::move(Collected.error()));
			else if (Work->IsCurrent())
			{
				Work->Pipelines = uint32(Initializers.size());
				auto Error = SubmitMaterialPSOs(Initializers, Work->Priority.load(), Entry.Active, Entry.Cached);
				if (!Error.empty()) Entry.Complete(std::move(Error));
				else Entry.Poll();
				if (Work->Phase == EPSOPhase::Pending && Work->IsCurrent())
					State->Pending.insert(Work->Id);
			}
		}
		catch (const std::exception& Error) { Entry.Complete(Error.what()); }
		if (!Work->IsCurrent()) State->Retire(Work->Id);
		Lock.unlock();
		Initializers.clear();
		Work->Notify();
		return Result;
	}

	auto FMaterialPSORequestManager::Pump() -> void
	{
		std::vector<std::shared_ptr<FMaterialPSOPrecacheWork>> Changed;
		{
			std::lock_guard Lock(State->Mutex);
			for (auto It = State->Pending.begin(); It != State->Pending.end();)
			{
				const auto Id = *It++;
				auto& Entry = State->Entries.at(Id);
				const auto& Work = Entry.Work;
				const auto Before = Work->GetProgress();
				if (Work->IsCurrent()) Entry.Poll();
				if (!Work->IsCurrent())
					Changed.push_back(State->Retire(Id));
				else if (Work->Phase == EPSOPhase::Completed)
				{
					State->Pending.erase(Id);
					Changed.push_back(Work);
				}
				else if (Before != Work->GetProgress()) Changed.push_back(Work);
			}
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
		State->Invalidate(false);
	}
	auto FMaterialPSORequestManager::SetPreparationConfigVersion(uint64 Version) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		require(Version && Version >= PreparationConfigVersion.load());
		PreparationConfigVersion = Version;
	}
	auto FMaterialPSORequestManager::InvalidateOutdatedPreparationConfigs() -> void
	{
		State->Invalidate(true);
	}

	auto FMaterialPSORequestManager::Close() -> void
	{
		{ std::lock_guard Lock(State->Mutex); State->Closed = true; }
		Invalidate();
	}
}
