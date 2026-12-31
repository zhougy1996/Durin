#if DURIN_WITH_EDITOR
#include "MaterialShaderMapInputs.h"
#include "MaterialShaderReload.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialShaderMapRegistry.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShared.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/Material.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto CheckMaterialCompileGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}
	}

	auto FShaderCompilingManager::FindOrBeginShaderMap(const std::shared_ptr<FMaterial>& Resource,
		const DMaterial& Source, FMaterialShaderMapInputs&& Inputs)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (auto Resident = FMaterialShaderMapRegistry::Find(Inputs.Id)) return Resident;
		FDependency Dependency{Resource};
		if (!Resource->bForCooking && Source.GetFunctionPreviewOutput().IsValid())
			Dependency.Preview = Source.GetCachedExpressionData();

		std::unique_lock Lock(CompileQueueMutex);
		auto [Entry, Start] = CompilingMaterials.try_emplace(Inputs.Id, NextCompilingId);
		const auto Id = Entry->second;
		if (Start)
		{
			++NextCompilingId;
			auto Map = std::unique_ptr<FMaterialShaderMap>(new FMaterialShaderMap);
			Map->ShaderMapId = Inputs.Id;
			ShaderMapJobs.emplace(Id, FShaderMapJobs{.Owner = FMaterialJobs{.Map = std::move(Map)}});
		}
		check(!Resource->GameThreadCompilingShaderMapId);
		Resource->GameThreadCompilingShaderMapId = Id;
		auto& Batch = ShaderMapJobs.at(Id);
		Batch.Consumers.push_back(std::move(Dependency));
		Lock.unlock();
		if (!Resource->bForCooking) MaterialReload::Track(Resource, &Inputs);
		if (Start) StartMaterialCompilation(Id, std::get<FMaterialJobs>(Batch.Owner), Source, std::move(Inputs));
		return {};
	}

	auto FShaderCompilingManager::IsCompilingMap(uint64 CompilingId, FMaterialShaderMapId MapId) const -> bool
	{
		std::lock_guard Lock(CompileQueueMutex);
		const auto It = CompilingMaterials.find(MapId);
		return It != CompilingMaterials.end() && It->second == CompilingId;
	}

	auto FShaderCompilingManager::RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource) -> uint64
	{
		CheckMaterialCompileGameThread();
		if (!Resource->HasPendingCompilation()) return 0;
		uint64 OrphanId = 0;
		{
			std::lock_guard Lock(CompileQueueMutex);
			const auto Id = std::exchange(Resource->GameThreadCompilingShaderMapId, 0);
			auto& Consumers = ShaderMapJobs.at(Id).Consumers;
			const auto Removed = std::erase_if(Consumers, [&](const auto& Item) { return Item.Resource == Resource; });
			check(Removed == 1);
			if (Consumers.empty())
			{
				CancelJobsLocked(Id);
				OrphanId = Id;
			}
		}
		if (!Resource->bForCooking) MaterialReload::Track(Resource);
		return OrphanId;
	}

	auto FShaderCompilingManager::ProcessAsyncResults(uint32 MaximumCompletions,
		std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
		const FMaterial* Resource) -> void
	{
		CheckMaterialCompileGameThread();
		std::unordered_set<DMaterialInterface*> Changed;
		uint32 Consumed = 0;
		uint64 LastId = 0;
		while (Consumed < MaximumCompletions && (!Deadline || std::chrono::steady_clock::now() < *Deadline)) {
			FShaderMapJobs Batch;
			{
				std::lock_guard QueueLock(CompileQueueMutex);
				const auto Next = Resource ? ShaderMapJobs.find(Resource->GameThreadCompilingShaderMapId)
					: std::find_if(ShaderMapJobs.upper_bound(LastId), ShaderMapJobs.end(),
						[](const auto& Entry) { return Entry.second.IsComplete(); });
				if (Next == ShaderMapJobs.end() || !Next->second.IsComplete()) break;
				LastId = Next->first;
				Batch = std::move(Next->second);
				ShaderMapJobs.erase(Next);
				if (!Batch.IsGlobal())
					CompilingMaterials.erase(std::get<FMaterialJobs>(Batch.Owner).Map->GetShaderMapId());
			}
			++Consumed;
			if (Batch.IsGlobal())
			{
				PublishGlobal(std::move(Batch));
				continue;
			}
			auto& Jobs = std::get<FMaterialJobs>(Batch.Owner);
			auto& Building = Jobs.Map;
			const auto MapId = Building->GetShaderMapId();
			auto Status = EShaderBuildStatus::Error;
			try { Status = FinalizeMaterial(Jobs, Batch.Diagnostics); }
			catch (...) { Batch.Diagnostics.push_back({.Message = "Material shader map assembly failed."}); }

			std::shared_ptr<const FMaterialShaderMap> Map;
			if (Status == EShaderBuildStatus::Ok)
			{
				if (Building->GetCompilationOutput().bIncludeEditorPasses &&
					!MaterialReload::AreCurrent(Building->Target, Building->Dependencies))
					Status = EShaderBuildStatus::Canceled;
				else Map = FMaterialShaderMapRegistry::Register(std::move(Building));
			}
			for (const auto& Dependency : Batch.Consumers)
			{
				const auto& Target = Dependency.Resource;
				if (Target->GameThreadCompilingShaderMapId != LastId) continue;
				Target->GameThreadCompilingShaderMapId = 0;
				if (Status == EShaderBuildStatus::Canceled) continue;
				auto* Material = Target->bForCooking ? nullptr : Target->GetMaterialInterface();
				if (!Target->bForCooking)
				{
					if (!IsValid(Material) || Material->ResolveShaderResourceOwner() != Material) continue;
					const auto* Base = Cast<DMaterial>(Material);
					if (Base && Base->GetFunctionPreviewOutput().IsValid() && Base->GetCachedExpressionData() != Dependency.Preview.lock()) continue;
				}
				const auto Previous = Target->GetGameThreadShaderMap();
				Target->Diagnostics = Batch.Diagnostics;
				if (Target->InstallCompiledShaderMap(Material, Map, MapId) && Material)
					CompiledAssets.emplace_back(Material);
				if (Material && Previous != Target->GetGameThreadShaderMap()
					&& Target->Configuration.MatchesBackendAndQuality(Material->GetRenderingConfiguration()))
					Changed.insert(Material);
			}
		}
		FMaterial::PropagateShaderChanges(Changed);
	}
}
#endif
