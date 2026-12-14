#include "MaterialDiagnosticSources.h"
#include "MaterialShaderReload.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialUpdateContext.h"
#include "DObject/ObjectLifecycle.h"
#include "MaterialTranslatedProgram.h"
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

	// Finished work remains reusable until delivery. A canceled producer can still have consumers.
	auto FShaderCompilingManager::GetPendingShaderMapId(uint64 CompilingId) const -> FMaterialShaderMapId
	{
#if DURIN_WITH_EDITOR
		std::lock_guard Lock(MaterialMutex);
		const auto& Map = CompilingShaderMaps.at(CompilingId);
		if (!Map->bCanceled) return Map->GetShaderMapId();
#endif
		return {};
	}

	auto FShaderCompilingManager::RecordResidentHit() -> void
	{
		std::lock_guard Lock(MaterialMutex);
		++MaterialStatistics.RetainedHits;
	}

	auto FShaderCompilingManager::RemoveCompilingDependency(const std::shared_ptr<FMaterial>& Resource, bool bCountCancellation) -> uint64
	{
		CheckMaterialCompileGameThread();
		if (!Resource->HasPendingPreparation()) return 0;
		Resource->PendingShaderMapLayout.reset();
		Resource->GraphCapture.reset();
		uint64 OrphanId = 0;
#if DURIN_WITH_EDITOR
		std::shared_ptr<FMaterialShaderMap> Orphan;
		{
			std::scoped_lock Lock(MaterialMutex);
			const auto Id = std::exchange(Resource->GameThreadCompilingShaderMapId, 0);
			const auto& Producer = CompilingShaderMaps.at(Id);
			const auto Removed = std::erase(Producer->CompilingMaterialDependencies, Resource);
			check(Removed == 1);
			if (Producer->CompilingMaterialDependencies.empty())
			{
				if (Producer->bFinalized) std::erase(ShaderMapsToUpdate, Id);
				Orphan = Producer;
			}
			check(OutstandingMaterialConsumers > 0);
			--OutstandingMaterialConsumers;
			if (bCountCancellation) ++MaterialStatistics.CanceledRequests;
		}
		if (Orphan)
		{
			OrphanId = Orphan->CompilingId;
			CancelIfUnused(Orphan);
		}
#endif
		if (!Resource->bForCooking) MaterialReload::Track(Resource);
		return OrphanId;
	}


	auto FShaderCompilingManager::ProcessMaterialResults(uint32 MaximumCompletions,
		std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
		const FMaterial* Resource, FObjectCacheContext* Context) -> void
	{
#if DURIN_WITH_EDITOR
		CheckMaterialCompileGameThread();
		std::optional<FMaterialUpdateContext> Updates;
		std::optional<FObjectCacheContext> Objects;
		uint32 Consumed = 0;
		while (Consumed < MaximumCompletions && (!Deadline || std::chrono::steady_clock::now() < *Deadline)) {
			std::shared_ptr<FMaterial> Target;
			std::shared_ptr<FMaterialShaderMap> Compilation;
			{
				std::scoped_lock Lock(MaterialMutex);
				if (ShaderMapsToUpdate.empty()) break;
				const auto Next = Resource ? std::ranges::find(ShaderMapsToUpdate, Resource->GameThreadCompilingShaderMapId)
					: ShaderMapsToUpdate.begin();
				if (Next == ShaderMapsToUpdate.end()) break;
				Compilation = CompilingShaderMaps.at(*Next);
				auto& Materials = Compilation->CompilingMaterialDependencies;
				const auto Item = Resource ? std::ranges::find(Materials, Resource, &std::shared_ptr<FMaterial>::get)
					: Materials.begin();
				require(Item != Materials.end());
				Target = std::move(*Item);
				Materials.erase(Item);
				check(Target->GameThreadCompilingShaderMapId == *Next);
				Target->GameThreadCompilingShaderMapId = 0;
				if (Materials.empty()) ShaderMapsToUpdate.erase(Next);
			}
			bool Installed = false;
			try {
				auto* Material = Target->bForCooking ? nullptr : Target->GetMaterialInterface();
				if (Target->bForCooking || IsValid(Material))
				{
					if (!Target->bForCooking && !Context)
						Context = &Objects.emplace(Updates.emplace(FMaterialUpdateContext::EOptions::SkipRecacheStaticPermutations));
					Installed = Target->ApplyCompilationResult(Material, *Compilation, Context);
				}
				else
				{
					Target->PendingShaderMapLayout.reset();
					Target->GraphCapture.reset();
					Target->Outcome = EMaterialCompileState::Canceled;
				}
				if (Installed && Material) CompiledAssets.emplace_back(Material);
			}
			catch (...) {
				std::scoped_lock Lock(MaterialMutex);
				++MaterialStatistics.FailedRequests;
				check(OutstandingMaterialConsumers > 0); --OutstandingMaterialConsumers;
				throw;
			}
			// Count only at delivery. Cancellation can still withdraw a queued result.
			std::scoped_lock Lock(MaterialMutex);
			if (Installed) ++MaterialStatistics.CompletedRequests;
			else if (Target->Outcome == EMaterialCompileState::Failed) ++MaterialStatistics.FailedRequests;
			else ++MaterialStatistics.CanceledRequests;
			check(OutstandingMaterialConsumers > 0); --OutstandingMaterialConsumers; ++Consumed;
		}
#endif
	}

	auto FShaderCompilingManager::GetMaterialStatistics() const -> FMaterialCompilationStatistics
	{
		std::scoped_lock Lock(MaterialMutex);
		FMaterialCompilationStatistics Result = MaterialStatistics;
		Result.bAcceptingRequests = IsAcceptingMaterialRequests();
#if DURIN_WITH_EDITOR
		for (const auto& [Id, Map] : CompilingShaderMaps)
		{
			if (Map->bFinalized) Result.PendingPublicationCount += static_cast<uint32>(Map->CompilingMaterialDependencies.size());
			else if (!Map->CompilingMaterialDependencies.empty()) ++Result.InFlightCount;
		}
#endif
		Result.OutstandingConsumerCount = OutstandingMaterialConsumers;
		const auto Cache = FMaterialShaderMap::GetCacheStats();
		Result.RetainedProgramCount = Cache.first; Result.RetainedProgramBytes = Cache.second;
		return Result;
	}
}
