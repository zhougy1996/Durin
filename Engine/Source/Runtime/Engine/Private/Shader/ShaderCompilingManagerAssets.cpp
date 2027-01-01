#if DURIN_WITH_EDITOR
#include "Materials/MaterialShared.h"
#include "Materials/MaterialUpdateContext.h"
#include "Shader/ShaderCompilingManager.h"
#include "Tasks/TaskScheduler.h"
#include "Materials/MaterialShaderReload.h"
#include "Materials/MaterialShaderMapLayout.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/AssetCompilationNotifications.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Materials/Material.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		std::atomic<EMaterialShaderReloadScope> GPendingShaderReloadScope = EMaterialShaderReloadScope::None;
		auto CheckMaterialCompileGameThread() -> void { if (GIsGameThreadIdInitialized) CheckGameThread(); }
	}

	auto IsMaterialCompilationAcceptingRequests() -> bool
	{
		return FAssetCompilingManager::Get().IsAcceptingRequests();
	}

	auto NotifyMaterialShaderReload(EMaterialShaderReloadScope Scope) -> void
	{
		auto Current = GPendingShaderReloadScope.load(std::memory_order_acquire);
		while (Current < Scope
			&& !GPendingShaderReloadScope.compare_exchange_weak(
				Current, Scope, std::memory_order_acq_rel)) {}
	}

	auto FShaderCompilingManager::Start() -> FAssetCompilerStartResult
	{
		if (!IsTaskSchedulerRunning()) return {EAssetCompilerStartError::SchedulerUnavailable};
		return {};
	}
	auto FShaderCompilingManager::GetNumRemainingAssets() const -> uint64
	{
		uint64 Count = 0;
		std::lock_guard Lock(CompileQueueMutex);
		for (const auto& [Id, Batch] : ShaderMapJobs)
		{
			if (Batch.IsGlobal()) Count += std::max<size_t>(1, std::get<FGlobalShaderJobs>(Batch.Owner).Jobs.size());
			else Count += std::max<size_t>(1, Batch.Consumers.size());
		}
		return Count;
	}
	void FShaderCompilingManager::FResults::Publish()
	{
		FMaterialUpdateContext::PropagateShaderChanges(Changed);
		AssetPrivate::PublishCompiledAssets(FName("Durin.Shader"), std::move(CompiledAssets));
	}

	auto FShaderCompilingManager::FinishResourceCompilation(const FMaterial& Resource, FResults& Results) -> void
	{
		while (const auto Id = Resource.GetGameThreadCompilingShaderMapId())
		{
			FinishCompilation(Id);
			ProcessAsyncResults(1, {}, Results, &Resource);
		}
	}

	auto FShaderCompilingManager::FinishCompilationForObjects(std::span<DObject* const> Objects) -> void
	{
		FResults Results;
		for (auto* Object : Objects)
			if (auto* Material = Cast<DMaterialInterface>(Object); IsValid(Material))
				if (auto* Owner = Material->ResolveShaderResourceOwner())
					for (const auto& Resource : Owner->MaterialResources)
						FinishResourceCompilation(*Resource, Results);
		Results.Publish();
	}

	auto FShaderCompilingManager::MarkCompilationAsCanceled(std::span<DObject* const> Objects)
		-> void
	{
		CheckMaterialCompileGameThread();
		for (DObject* Object : Objects)
			if (auto* Material = Cast<DMaterialInterface>(Object); IsValid(Material))
			{
				Material->CancelResourceCompilation();
			}
	}
	auto FShaderCompilingManager::ProcessAsyncTasks(const FAssetCompileProcessParams& Params) -> void
	{
		CheckMaterialCompileGameThread();
		if (Params.Deadline && std::chrono::steady_clock::now() >= *Params.Deadline) return;
		FResults Results;
		const auto Scope = GPendingShaderReloadScope.exchange(
			EMaterialShaderReloadScope::None, std::memory_order_acq_rel);
		if (Scope != EMaterialShaderReloadScope::None && GetAssetRuntimeConfiguration().RequiresCookedPayload())
			MaterialReload::TakeAffected();
		else if (Scope == EMaterialShaderReloadScope::Changed)
		{
			for (auto& Weak : MaterialReload::TakeAffected())
				if (auto Resource = Weak.lock())
					if (auto* Material = Resource->GetMaterialInterface(); IsValid(Material))
						Material->ReloadResourceShaders(Resource, Scope, Results.Changed);
		}
		else if (Scope == EMaterialShaderReloadScope::All)
		{
			ClearMaterialShaderMapLayouts();
			MaterialReload::TakeAffected();
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Material) || Material->ResolveShaderResourceOwner() != Material) continue;
				Material->FindOrCreateCompilationResource(DMaterialInterface::GetRenderingConfiguration());
				const auto Resources = Material->MaterialResources;
				for (auto& Resource : Resources) Material->ReloadResourceShaders(Resource, Scope, Results.Changed);
			}
		}

		ProcessAsyncResults(Params.Deadline ? 64u : std::numeric_limits<uint32>::max(), Params.Deadline, Results);
		Results.Publish();
	}
	auto FShaderCompilingManager::FinishAllCompilation() -> void
	{
		for (;;) {
			BlockOnAllShaderMapCompletion();
			ProcessAsyncTasks({});
			if (GetNumRemainingAssets() == 0) break;
		}
	}
	void FShaderCompilingManager::CancelAndDrainShaderMaps()
	{
		CheckMaterialCompileGameThread();
		// RHI release is independent of terminal compiler shutdown. Do not publish during teardown.
		std::vector<FDependency> Detached;
		std::list<FCompileJob> Queued;
		{
			std::lock_guard Lock(CompileQueueMutex);
			// Remove queued work in one pass instead of scanning both queues for every map.
			Queued.splice(Queued.end(), UrgentJobs);
			Queued.splice(Queued.end(), NormalJobs);
			for (const auto& Job : Queued) --*ShaderMapJobs.at(Job.Id).NumPendingJobs;
			for (auto It = ShaderMapJobs.begin(); It != ShaderMapJobs.end();)
			{
				auto& [Id, Batch] = *It++;
				if (Batch.Discard) continue;
				for (auto& Dependency : Batch.Consumers)
				{
					Dependency.Resource->GameThreadCompilingShaderMapId = 0;
					Detached.push_back(std::move(Dependency));
				}
				Batch.Consumers.clear();
				CancelJobsLocked(Id);
			}
		}
		Queued.clear();
		for (const auto& Dependency : Detached)
			if (!Dependency.Resource->bForCooking) MaterialReload::Track(Dependency.Resource);
		BlockOnAllShaderMapCompletion();
	}

	auto FShaderCompilingManager::Shutdown() -> void
	{
		{
			std::lock_guard Lock(CompileQueueMutex);
			if (std::exchange(bShuttingDown, true)) return;
		}
		FinishAllCompilation();
	}
}
#endif
