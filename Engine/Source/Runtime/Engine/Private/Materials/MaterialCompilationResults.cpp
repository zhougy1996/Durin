#if DURIN_WITH_EDITOR
#include "MaterialShaderMapCompilation.h"
#include "MaterialShaderMapLayout.h"
#include "DerivedDataRequestOwner.h"
#include "MaterialShaderReload.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialShaderMapRegistry.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialUpdateContext.h"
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

	auto FMaterial::GetGameThreadCompilingShaderMapId() const -> uint64
	{
		CheckMaterialCompileGameThread();
		return GameThreadCompilingShaderMapId;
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
		if (!Resource->bForCooking) MaterialReload::Track(Resource, &Inputs.Environment);
		if (Submission) Compilation->Start(Source, std::move(Inputs));
		return Compilation->Result;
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
				if (Producer->Queued) std::erase(ShaderMapsToUpdate, Id);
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
		const FMaterial* Resource, FObjectCacheContext* Context) -> void
	{
		CheckMaterialCompileGameThread();
		std::optional<FMaterialUpdateContext> Updates;
		std::optional<FObjectCacheContext> Objects;
		uint32 Consumed = 0;
		while (Consumed < MaximumCompletions && (!Deadline || std::chrono::steady_clock::now() < *Deadline)) {
			std::shared_ptr<FMaterialShaderMapCompilation> Compilation;
			std::vector<FShaderCode> Available;
			std::vector<FMaterialShaderMapCompilation::FDependency> Consumers;
			bool Final;
			{
				std::scoped_lock Lock(FMaterialShaderMapRegistry::Mutex);
				if (ShaderMapsToUpdate.empty()) break;
				const auto Next = Resource ? std::ranges::find(ShaderMapsToUpdate, Resource->GameThreadCompilingShaderMapId)
					: ShaderMapsToUpdate.begin();
				if (Next == ShaderMapsToUpdate.end()) break;
				Compilation = CompilingShaderMaps.at(*Next);
				ShaderMapsToUpdate.erase(Next);
				Compilation->Queued = false;
				Final = Compilation->Finished;
				Available = Final ? std::move(Compilation->Code) : Compilation->Code;
				Consumers = Final ? std::move(Compilation->Consumers) : Compilation->Consumers;
			}

			// Coalesce all completed jobs since the last pump into one immutable rendering version.
			std::shared_ptr<const FMaterialShaderMap> Map;
			try { Map = Compilation->Assemble(Available, Final); }
			catch (...)
			{
				if (Final) Compilation->Diagnostics.push_back({.Message = "Material shader map assembly failed."});
			}
			++Consumed;
			if (!Final && !Map) continue;
			if (Final)
			{
				std::scoped_lock Lock(FMaterialShaderMapRegistry::Mutex);
				auto* Entry = FMaterialShaderMapRegistry::Find(Compilation->ShaderMapId);
				if (!Entry || Entry->CompilingId != Compilation->CompilingId) Compilation->Canceled = true;
				else
				{
					Entry->CompilingId = 0;
					if (Map) Map = Entry->Publish(std::move(Map));
				}
			}
			Compilation->Result = std::move(Map);
			for (const auto& Dependency : Consumers)
			{
				const auto& Target = Dependency.Resource;
				if (Target->GameThreadCompilingShaderMapId != Compilation->CompilingId) continue;
				if (Final) Target->GameThreadCompilingShaderMapId = 0;
				auto* Material = Target->bForCooking ? nullptr : Target->GetMaterialInterface();
				if (!Target->bForCooking && !IsValid(Material)) continue;
				if (!Target->bForCooking && !Context)
					Context = &Objects.emplace(Updates.emplace());
				if (Target->ApplyCompilationResult(Material, *Compilation, Dependency.Preview, Context) && Final && Material)
					CompiledAssets.emplace_back(Material);
			}
		}
	}
}
#endif
