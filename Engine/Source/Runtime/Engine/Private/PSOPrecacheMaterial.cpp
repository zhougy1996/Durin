#include "PSOPrecacheMaterial.h"
#include "PSOPrecacheSubmission.h"
#include "Materials/MaterialInterface.h"
#include "PSOPrecache.h"
#include "PipelineStateCache.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/ObjectCacheContext.h"

#include "Shader/ShaderCompilerCore.h"
#include "RHIDefinitions.h"
#include "RHIResources.h"

namespace Durin
{
	// GT publishes settings before the corresponding RT cleanup runs.
	static uint64 PreparationConfigVersion = 0; // Protected by the manager mutex.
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
		EPSOPrecachePriority Priority;
		EMaterialPSOPrecacheState Status = EMaterialPSOPrecacheState::Pending;
		std::string Diagnostic;
		bool Failed = false;

		bool IsPreparationConfigCurrent() const
		{
			const auto Version = PreparationConfigVersion;
			return !Version || Version == Key->PreparationConfig.Version;
		}
		bool IsCurrent() const
		{
			return IsPreparationConfigCurrent() && Key->ShaderGeneration == GetShaderReloadGeneration();
		}
		void Boost(EPSOPrecachePriority Value)
		{
			if (Status != EMaterialPSOPrecacheState::Pending || Value <= Priority
				|| Value >= EPSOPrecachePriority::Num || !IsCurrent()) return;
			Priority = Value;
			for (const auto& Pipeline : Active)
				PipelineStateCache::BoostPrecachePriority(Pipeline.RequestID, Priority);
		}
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
				Diagnostic = std::move(*Error);
				Status = EMaterialPSOPrecacheState::Failed;
			}
			else Status = EMaterialPSOPrecacheState::Ready;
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

		// Only one pending job set per weak owner. GT reset removes the old set
		// (including queued completion) before that key can be reused.
		std::unordered_map<FMaterialPSOPrecacheRequestID, std::unordered_set<FObjectKey>> Waiters;
		std::unordered_map<FObjectKey, size_t> Remaining;
		std::unordered_set<FObjectKey> Completed;
		bool RefreshOwners = false;

		auto Lookup(FMaterialPSOPrecacheRequestID Id) -> FMaterialPSOEntry*
		{
			auto It = Entries.find(Id);
			return It != Entries.end() && It->second.IsCurrent() ? &It->second : nullptr;
		}
		void Signal(FMaterialPSOPrecacheRequestID Id)
		{
			auto Node = Waiters.extract(Id);
			if (Node.empty()) return;
			for (const auto& Owner : Node.mapped())
			{
				if (--Remaining.at(Owner)) continue;
				Remaining.erase(Owner);
				Completed.insert(Owner);
			}
		}
		void Retire(FMaterialPSOPrecacheRequestID Id)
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
			Signal(Id);
		}

		void Invalidate(bool OnlyOutdated)
		{
			for (auto It = Entries.begin(); It != Entries.end();)
			{
				auto Candidate = It++;
				if (!OnlyOutdated || !Candidate->second.IsPreparationConfigCurrent())
					Retire(Candidate->first);
			}
		}
	};

	auto FMaterialPSORequestManager::ReleaseMaterial(FMaterial& Material) -> bool
	{
		std::lock_guard Lock(State->Mutex);
		const auto& IDs = Material.PrecachedPSORequestIDs;
		if (IDs.empty()) return false;
		while (!IDs.empty()) State->Retire(IDs.back());
		return true;
	}

	FMaterial::~FMaterial()
	{
		check(PrecachedPSORequestIDs.empty());
	}
	auto FMaterial::ReleasePSOPrecacheData(bool bNotify) -> void
	{
		if (!FMaterialPSORequestManager::Get().ReleaseMaterial(*this)) return;
		if (!bNotify || !IsComponentPSOPrecachingEnabled()) return;
		FObjectCacheContext Objects;
		for (auto* Primitive : Objects.GetPrimitivesAffectedByMaterial(GetMaterialInterface()))
			Primitive->RefreshStalePSOPrecache();
	}

	auto FMaterialPSORequestManager::GetState(FMaterialPSOPrecacheRequestID Id) const -> EMaterialPSOPrecacheState
	{
		std::lock_guard Lock(State->Mutex);
		auto* Entry = State->Lookup(Id);
		return Entry ? Entry->Status : EMaterialPSOPrecacheState::Stale;
	}

	auto FMaterialPSORequestManager::GetDiagnostic(FMaterialPSOPrecacheRequestID Id) const -> std::string
	{
		std::lock_guard Lock(State->Mutex);
		auto* Entry = State->Lookup(Id);
		return Entry ? Entry->Diagnostic : "Material PSO request retired.";
	}

	auto FMaterialPSORequestManager::BoostPriority(FMaterialPSOPrecacheRequestID Id, EPSOPrecachePriority Priority) -> void
	{
		std::lock_guard Lock(State->Mutex);
		if (auto* Entry = State->Lookup(Id)) Entry->Boost(Priority);
	}

	auto FMaterialPSORequestManager::CheckRequests(std::span<const FMaterialPSOPrecacheRequestID> IDs,
		EPSOPrecachePriority Priority) -> EMaterialPSOPrecacheState
	{
		std::lock_guard Lock(State->Mutex);
		auto Result = EMaterialPSOPrecacheState::Ready;
		for (const auto Id : IDs)
		{
			auto* Entry = State->Lookup(Id);
			if (!Entry) return EMaterialPSOPrecacheState::Stale;
			if (Entry->Status == EMaterialPSOPrecacheState::Failed) Result = Entry->Status;
			if (Entry->Status == EMaterialPSOPrecacheState::Pending)
			{
				Entry->Boost(Priority);
				if (Result == EMaterialPSOPrecacheState::Ready) Result = Entry->Status;
			}
		}
		return Result;
	}

	auto FMaterialPSORequestManager::WaitForRequests(FObjectKey Owner,
		std::span<const FMaterialPSOPrecacheRequestID> IDs) -> void
	{
		std::lock_guard Lock(State->Mutex);
		for (const auto Id : IDs)
			if (auto* Entry = State->Lookup(Id); Entry && Entry->Status == EMaterialPSOPrecacheState::Pending)
				if (State->Waiters[Id].insert(Owner).second) ++State->Remaining[Owner];
	}

	auto FMaterialPSORequestManager::StopWaiting(FObjectKey Owner,
		std::span<const FMaterialPSOPrecacheRequestID> IDs) -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Completed.erase(Owner);
		if (!State->Remaining.erase(Owner)) return;
		for (const auto Id : IDs)
		{
			auto It = State->Waiters.find(Id);
			if (It != State->Waiters.end() && It->second.erase(Owner) && It->second.empty())
				State->Waiters.erase(It);
		}
	}

	auto FMaterialPSORequestManager::TakeCompletions(std::unordered_set<FObjectKey>& Owners) -> bool
	{
		std::lock_guard Lock(State->Mutex);
		Owners.merge(State->Completed);
		State->Completed.clear();
		return std::exchange(State->RefreshOwners, false);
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
		std::erase_if(Active, [&](const auto& Pipeline) {
			const auto State = Pipeline.GetState();
			if (State == ERHIPipelineState::Pending) return false;
			Failed |= State != ERHIPipelineState::Ready;
			return true;
		});
		if (!Active.empty()) return;
		if (Failed) Complete("One or more required material PSOs failed.");
		else Complete();
	}

	auto FMaterialPSORequestManager::PrecachePSOs(FMaterialPSOPrecacheParams Params,
		const FMaterialPSOCollector& Collect) -> FMaterialPSOAdmission
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Elements = Params.VertexFactoryData.GetVertexElements();
		const auto& Options = Params.PrecachePSOParams;
		if (!Elements || Params.FeatureLevel > ERHIFeatureLevel::SM6 || Params.Priority >= EPSOPrecachePriority::Num
			|| (Params.PreparationConfig.Version && Params.PreparationConfig.FeatureLevel != Params.FeatureLevel)
			|| Options.Topology >= FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count)
			return std::unexpected("Invalid material PSO precache parameters or unsupported Vertex Factory.");
		if (!Params.Material || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel
			|| !Params.Material->GetGameThreadShaderMap())
			return std::unexpected("Material PSO request requires a matching accepted resource.");
		const auto* Owner = Params.Material->GetMaterialInterface();
		if (!Owner || Owner->IsPendingKill()
			|| Owner->GetMaterialResource(Params.FeatureLevel, Params.Material->Configuration.Quality) != Params.Material.get())
			return std::unexpected("Material PSO request requires an attached resource.");
		const auto Generation = GetShaderReloadGeneration();
		// Freeze the factory layout once. Priority is a property of the shared work.
		Params.VertexFactoryData.CustomDefaultVertexElements = *Elements;
		FMaterialPSOKey Key{Params.Material.get(), Generation, Params.FeatureLevel, Params.PreparationConfig,
			Params.VertexFactoryData, Options};
		std::unique_lock Lock(State->Mutex);
		if (State->Closed) return std::unexpected("Material PSO request manager is closed.");
		if (const auto Version = PreparationConfigVersion; Version && Version != Params.PreparationConfig.Version)
			return std::unexpected("Material PSO preparation configuration is stale.");
		if (auto It = State->Keys.find(Key); It != State->Keys.end())
		{
			State->Entries.at(It->second).Boost(Params.Priority);
			return It->second;
		}
		require(State->NextId != 0);
		const auto Id = State->NextId++;
		auto& IDs = Params.Material->PrecachedPSORequestIDs;
		const auto Inserted = State->Keys.emplace(std::move(Key), Id).first;
		State->Entries.emplace(Id, FMaterialPSOEntry{&Inserted->first, IDs.size(), Params.Priority});
		IDs.push_back(Id);
		Lock.unlock();

		// Collection can reenter and remove this entry. Look it up again under the lock.
		FPSOPrecacheDataArray Initializers;
		FPSOCollectorResult Collected;
		try { Collected = Collect(Params, Initializers); }
		catch (const std::exception& Error) { Collected = std::unexpected(Error.what()); }

		Lock.lock();
		auto It = State->Entries.find(Id);
		if (It == State->Entries.end())
		{
			Lock.unlock();
			return Id;
		}
		auto& Entry = It->second;
		try
		{
			if (!Collected) Entry.Complete(std::move(Collected.error()));
			else if (Entry.IsCurrent())
			{
				auto Error = SubmitMaterialPSOs(Initializers, Entry.Priority, Entry.Active, Entry.Cached);
				if (!Error.empty()) Entry.Complete(std::move(Error));
				else Entry.Poll();
				if (Entry.Status == EMaterialPSOPrecacheState::Pending && Entry.IsCurrent())
					State->Pending.insert(Id);
			}
		}
		catch (const std::exception& Error) { Entry.Complete(Error.what()); }
		if (!Entry.IsCurrent()) State->Retire(Id);
		else if (Entry.Status != EMaterialPSOPrecacheState::Pending) State->Signal(Id);
		Lock.unlock();
		return Id;
	}

	auto FMaterialPSORequestManager::Pump() -> void
	{
		std::lock_guard Lock(State->Mutex);
		for (auto It = State->Pending.begin(); It != State->Pending.end();)
		{
			const auto Id = *It++;
			auto& Entry = State->Entries.at(Id);
			if (!Entry.IsCurrent()) State->Retire(Id);
			else
			{
				Entry.Poll();
				if (Entry.Status == EMaterialPSOPrecacheState::Pending) continue;
				State->Pending.erase(Id);
				State->Signal(Id);
			}
		}
	}
	auto FMaterialPSORequestManager::GetPendingRequestCount() const -> size_t
	{
		std::lock_guard Lock(State->Mutex);
		return State->Pending.size();
	}
	auto FMaterialPSORequestManager::Invalidate() -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Invalidate(false);
		State->RefreshOwners = !State->Closed;
	}
	auto FMaterialPSORequestManager::SetPreparationConfigVersion(uint64 Version) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		std::lock_guard Lock(State->Mutex);
		require(Version && Version >= PreparationConfigVersion);
		PreparationConfigVersion = Version;
		State->RefreshOwners = true;
	}
	auto FMaterialPSORequestManager::InvalidateOutdatedPreparationConfigs() -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Invalidate(true);
	}

	auto FMaterialPSORequestManager::Close() -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Closed = true;
		State->Invalidate(false);
		check(State->Waiters.empty() && State->Remaining.empty());
		State->RefreshOwners = false;
		State->Completed.clear();
	}
}
