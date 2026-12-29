#include "PSOPrecacheMaterial.h"
#include "PSOPrecacheSubmission.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "PSOPrecache.h"
#include "PipelineStateCache.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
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
		FMaterialDrawPolicy DrawPolicy;
		ERHIFeatureLevel FeatureLevel;
		FSceneRenderPreparationConfig PreparationConfig;
		FPSOPrecacheVertexFactoryData VertexFactoryData;
		FPSOPrecacheParams Options;
#if DURIN_WITH_EDITOR
		uint64 ShaderGeneration = GetShaderReloadGeneration();
#endif
		auto operator==(const FMaterialPSOKey&) const -> bool = default;
	};
	struct FMaterialPSOKeyHash
	{
		auto operator()(const FMaterialPSOKey& Key) const -> size_t
		{
			size_t Hash = FVertexDeclarationElementListHasher{}(*Key.VertexFactoryData.GetDefaultVertexElements());
			const auto Combine = [&](size_t Value) { Hash ^= Value + 0x9e3779b9u + (Hash << 6) + (Hash >> 2); };
			Combine(std::hash<const FMaterial*>{}(Key.Material));
			Combine(static_cast<size_t>(Key.DrawPolicy.DepthWritePolicy));
			Combine(Key.DrawPolicy.bIsSky);
			Combine(std::hash<const FVertexFactoryType*>{}(Key.VertexFactoryData.GetVertexFactoryType()));
#if DURIN_WITH_EDITOR
			Combine(Key.ShaderGeneration);
#endif
			Combine(Key.PreparationConfig.Version);
			const auto& Options = Key.Options;
			Combine(static_cast<size_t>(Options.Topology));
			Combine(size_t(Options.bReverseCulling) | Options.bDisableBackFaceCulling << 1
				| Options.Participation.bCastShadow << 2 | Options.Participation.bRenderInMainPass << 3);
			return Hash;
		}
	};

	struct FMaterialPSOEntry
	{
		const FMaterialPSOKey* Key;
		size_t MaterialIndex;
		EPSOPrecachePriority Priority;
		std::vector<FPSOPrecacheRequestResult> Active;
		std::vector<FPSOPrecacheRequestID> Cached;

		auto Pending() -> const std::vector<FPSOPrecacheRequestResult>&
		{
			std::erase_if(Active, [](const auto& Request) { return Request.AsyncCompileEvent.IsCompleted(); });
			return Active;
		}
		void AppendCompileEvents(std::vector<Tasks::FTask>& Out)
		{
			for (const auto& Request : Pending()) Out.push_back(Request.AsyncCompileEvent);
		}

		bool IsPreparationConfigCurrent() const
		{
			return PreparationConfigVersion == Key->PreparationConfig.Version;
		}
		bool IsCurrent() const
		{
#if DURIN_WITH_EDITOR
			if (Key->ShaderGeneration != GetShaderReloadGeneration()) return false;
#endif
			return IsPreparationConfigCurrent();
		}
		void Boost(EPSOPrecachePriority Value)
		{
			if (Value <= Priority || Value >= EPSOPrecachePriority::Num) return;
			Priority = Value;
			for (const auto& Request : Pending())
				PipelineStateCache::BoostPrecachePriority(Request.RequestID, Priority);
		}

		void ReleaseCached()
		{
			// RHI only decrements and queues cleanup. It never calls back into Engine.
			for (const auto ID : Cached) PipelineStateCache::ReleasePrecachedPSO(ID);
			std::vector<FPSOPrecacheRequestID>().swap(Cached);
		}
	};

	struct FMaterialPSORequestManager::FState
	{
		std::mutex Mutex;
		// Map nodes survive rehash. All indexes and material ID lists share Mutex.
		std::unordered_map<FMaterialPSOKey, FMaterialPSOPrecacheRequestID, FMaterialPSOKeyHash> Keys;
		std::unordered_map<FMaterialPSOPrecacheRequestID, FMaterialPSOEntry> Entries;
		FMaterialPSOPrecacheRequestID NextId = 1;
		bool Closed = true;

		auto Lookup(FMaterialPSOPrecacheRequestID Id) -> FMaterialPSOEntry*
		{
			auto It = Entries.find(Id);
			return It != Entries.end() && It->second.IsCurrent() ? &It->second : nullptr;
		}
		void Retire(FMaterialPSOPrecacheRequestID Id)
		{
			auto Node = Entries.extract(Id);
			auto& Entry = Node.mapped();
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

	auto FMaterialPSORequestManager::ReleaseMaterial(FMaterial& Material) -> void
	{
		std::lock_guard Lock(State->Mutex);
		const auto& IDs = Material.PrecachedPSORequestIDs;
		while (!IDs.empty()) State->Retire(IDs.back());
	}

	FMaterial::~FMaterial()
	{
		check(PrecachedPSORequestIDs.empty());
	}
	auto FMaterial::ReleasePSOPrecacheData() -> void
	{
		FMaterialPSORequestManager::Get().ReleaseMaterial(*this);
	}

	auto FMaterialPSORequestManager::BoostPriority(std::span<const FMaterialPSOPrecacheRequestID> IDs,
		EPSOPrecachePriority Priority) -> void
	{
		std::lock_guard Lock(State->Mutex);
		for (const auto Id : IDs)
			if (auto* Entry = State->Lookup(Id)) Entry->Boost(Priority);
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
		require(ConfigVersion && State->Closed && State->Entries.empty());
		PreparationConfigVersion = ConfigVersion;
		State->Closed = false;
	}

	auto FMaterialPSOPrecacheParams::GetDrawProperties() const -> FMaterialStaticProperties
	{
		return DrawPolicy.Apply(Material->GetGameThreadShaderMap()->GetCompilationOutput().StaticProperties);
	}

	auto FMaterialPSORequestManager::PrecachePSOs(const FMaterialPSOPrecacheParams& Params,
		std::vector<Tasks::FTask>& OutCompileEvents) -> FMaterialPSOPrecacheRequestID
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto& Options = Params.PrecachePSOParams;
		if (!Params.VertexFactoryData.GetDefaultVertexElements() || Params.FeatureLevel > ERHIFeatureLevel::SM6 || Params.Priority >= EPSOPrecachePriority::Num
			|| Params.PreparationConfig.FeatureLevel != Params.FeatureLevel
			|| Options.Topology >= FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count)
			return 0;
		if (!Params.Material || Params.Material->Configuration.FeatureLevel != Params.FeatureLevel) return 0;
		const auto ShaderMap = Params.Material->GetGameThreadShaderMap();
		if (!ShaderMap) return 0;
		const auto* Owner = Params.Material->GetMaterialInterface();
		if (!Owner || Owner->IsPendingKill()
			|| Owner->GetMaterialResource(Params.FeatureLevel, Params.Material->Configuration.Quality) != Params.Material.get())
			return 0;
		FMaterialPSOKey Key{Params.Material.get(), Params.DrawPolicy, Params.FeatureLevel, Params.PreparationConfig,
			Params.VertexFactoryData, Options};
		std::unique_lock Lock(State->Mutex);
		if (State->Closed || PreparationConfigVersion != Params.PreparationConfig.Version) return 0;
		if (auto It = State->Keys.find(Key); It != State->Keys.end())
		{
			auto& Entry = State->Entries.at(It->second);
			Entry.Boost(Params.Priority);
			Entry.AppendCompileEvents(OutCompileEvents);
			return It->second;
		}
		require(State->NextId != 0);
		const auto Id = State->NextId++;
		auto& IDs = Params.Material->PrecachedPSORequestIDs;
		const auto Inserted = State->Keys.emplace(std::move(Key), Id).first;
		State->Entries.emplace(Id, FMaterialPSOEntry{&Inserted->first, IDs.size(), Params.Priority});
		IDs.push_back(Id);
		Lock.unlock();

		const auto Initializers = ShaderMap->CollectPSOPrecacheData(Params);

		// Renderer invalidation can retire the request while the game thread collects.
		std::lock_guard SubmitLock(State->Mutex);
		auto It = State->Entries.find(Id);
		if (It == State->Entries.end()) return 0;
		auto& Entry = It->second;
		if (!Entry.IsCurrent())
		{
			State->Retire(Id);
			return 0;
		}
		SubmitMaterialPSOs(Initializers, Entry.Priority, Entry.Active, Entry.Cached);
		Entry.AppendCompileEvents(OutCompileEvents);
		return Id;
	}

	auto FMaterialPSORequestManager::Invalidate() -> void
	{
		std::lock_guard Lock(State->Mutex);
		State->Invalidate(false);
	}
	auto FMaterialPSORequestManager::SetPreparationConfigVersion(uint64 Version) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		std::lock_guard Lock(State->Mutex);
		require(Version && Version >= PreparationConfigVersion);
		PreparationConfigVersion = Version;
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
	}
}
