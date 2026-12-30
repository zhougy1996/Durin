#if DURIN_WITH_EDITOR
#include "MaterialShaderMapCompilation.h"
#include "MaterialShaderMapInputs.h"
#include "DerivedDataRequestOwner.h"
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
		using FDependency = FMaterialShaderMapCompilation::FDependency;
		FDependency Dependency{Resource};
		if (!Resource->bForCooking && Source.GetFunctionPreviewOutput().IsValid())
			Dependency.Preview = Source.GetCachedExpressionData();
		const auto Id = Inputs.Id;
		CleanupFinishedShaderMaps();
		// Reserve the producer before walking the graph.
		std::unique_lock Lock(FMaterialShaderMapRegistry::Mutex);
		auto& Entry = FMaterialShaderMapRegistry::FindOrAdd(Id);
		if (auto Resident = Entry.Resident.lock()) return Resident;
		std::shared_ptr<FMaterialShaderMapCompilation> Compilation;
		if (Entry.CompilingId) Compilation = CompilingShaderMaps.at(Entry.CompilingId);
		std::optional<DerivedData::FRequestBarrier> Submission;
		if (!Compilation || Compilation->Canceled)
		{
			Compilation = std::make_shared<FMaterialShaderMapCompilation>(Id, NextCompilingId++);
			Submission.emplace(Compilation->Owner);
			CompilingShaderMaps.emplace(Compilation->CompilingId, Compilation);
			Entry.CompilingId = Compilation->CompilingId;
		}
		check(!Resource->GameThreadCompilingShaderMapId);
		Resource->GameThreadCompilingShaderMapId = Compilation->CompilingId;
		Compilation->Consumers.push_back(std::move(Dependency));
		Lock.unlock();
		if (!Resource->bForCooking) MaterialReload::Track(Resource, &Inputs);
		if (Submission) Compilation->Start(Source, std::move(Inputs));
		return {};
	}

	// Finished work remains reusable until delivery. A canceled producer can still have consumers.
	auto FShaderCompilingManager::GetPendingShaderMapId(uint64 CompilingId) const -> FMaterialShaderMapId
	{
		std::lock_guard Lock(FMaterialShaderMapRegistry::Mutex);
		const auto& Map = CompilingShaderMaps.at(CompilingId);
		if (!Map->Canceled) return Map->ShaderMapId;
		return {};
	}

	auto FShaderCompilingManager::RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource) -> uint64
	{
		CheckMaterialCompileGameThread();
		if (!Resource->HasPendingCompilation()) return 0;
		uint64 OrphanId = 0;
		{
			std::scoped_lock Lock(FMaterialShaderMapRegistry::Mutex);
			const auto Id = std::exchange(Resource->GameThreadCompilingShaderMapId, 0);
			const auto& Producer = CompilingShaderMaps.at(Id);
			const auto Removed = std::erase_if(Producer->Consumers, [&](const auto& Item) { return Item.Resource == Resource; });
			check(Removed == 1);
			if (Producer->Consumers.empty())
			{
				Producer->Canceled = true;
				std::erase(CompletedShaderMaps, Id);
				auto* Entry = FMaterialShaderMapRegistry::Find(Producer->ShaderMapId);
				if (Entry && Entry->CompilingId == Id) Entry->CompilingId = 0;
				OrphanId = Id;
			}
		}
		if (!Resource->bForCooking) MaterialReload::Track(Resource);
		return OrphanId;
	}

	auto FShaderCompilingManager::ProcessMaterialResults(uint32 MaximumCompletions,
		std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
		const FMaterial* Resource) -> void
	{
		CheckMaterialCompileGameThread();
		std::unordered_set<DMaterialInterface*> Changed;
		uint32 Consumed = 0;
		while (Consumed < MaximumCompletions && (!Deadline || std::chrono::steady_clock::now() < *Deadline)) {
			std::shared_ptr<FMaterialShaderMapCompilation> Compilation;
			std::vector<FMaterialShaderMapCompilation::FDependency> Consumers;
			{
				std::scoped_lock Lock(FMaterialShaderMapRegistry::Mutex);
				if (CompletedShaderMaps.empty()) break;
				const auto Next = Resource ? std::ranges::find(CompletedShaderMaps, Resource->GameThreadCompilingShaderMapId)
					: CompletedShaderMaps.begin();
				if (Next == CompletedShaderMaps.end()) break;
				Compilation = CompilingShaderMaps.at(*Next);
				CompletedShaderMaps.erase(Next);
				Consumers = std::move(Compilation->Consumers);
				check(!Consumers.empty());
			}

			std::shared_ptr<const FMaterialShaderMap> Map;
			try { Map = Compilation->Assemble(); }
			catch (...)
			{
				Compilation->Diagnostics.push_back({.Message = "Material shader map assembly failed."});
			}
			++Consumed;
			// Validate a shared authored result once, before caching or delivering it.
			if (Map && !Consumers.front().Resource->bForCooking && !MaterialReload::AreCurrent(Map->Target, Map->Dependencies))
				Compilation->Canceled = true;
			{
				std::scoped_lock Lock(FMaterialShaderMapRegistry::Mutex);
				auto* Entry = FMaterialShaderMapRegistry::Find(Compilation->ShaderMapId);
				if (!Entry || Entry->CompilingId != Compilation->CompilingId) Compilation->Canceled = true;
				else
				{
					Entry->CompilingId = 0;
					if (Map && !Compilation->Canceled) Map = Entry->Publish(std::move(Map));
				}
			}
			for (const auto& Dependency : Consumers)
			{
				const auto& Target = Dependency.Resource;
				if (Target->GameThreadCompilingShaderMapId != Compilation->CompilingId) continue;
				Target->GameThreadCompilingShaderMapId = 0;
				if (Compilation->Canceled) continue;
				auto* Material = Target->bForCooking ? nullptr : Target->GetMaterialInterface();
				if (!Target->bForCooking)
				{
					if (!IsValid(Material) || Material->ResolveShaderResourceOwner() != Material) continue;
					const auto* Base = Cast<DMaterial>(Material);
					if (Base && Base->GetFunctionPreviewOutput().IsValid() && Base->GetCachedExpressionData() != Dependency.Preview.lock()) continue;
				}
				const auto Previous = Target->GetGameThreadShaderMap();
				Target->Diagnostics = Compilation->Diagnostics;
				if (Target->InstallCompiledShaderMap(Material, Map, Compilation->ShaderMapId) && Material)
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
