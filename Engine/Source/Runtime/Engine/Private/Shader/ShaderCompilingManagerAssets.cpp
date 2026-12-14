#include "Shader/ShaderCompilingManager.h"
#include "Tasks/TaskScheduler.h"
#include "Materials/MaterialShaderReload.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Materials/MaterialCompileTypes.h"
#include "Asset/AssetCompilationNotifications.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Materials/Material.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialEditCompileQueue.h"
#include "Shader/ShaderMapPreparation.h"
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
		Accepting = true; return {};
	}
	auto FShaderCompilingManager::GetNumRemainingAssets() const -> uint64
	{
		return GetMaterialStatistics().OutstandingConsumerCount
			+ Private::GetMaterialEditCompileQueue().Num()
			+ GetNumRemainingShaderJobs() + GetNumRemainingMaterialShaderMaps();
	}
	auto FShaderCompilingManager::FinishResourceCompilation(const std::shared_ptr<const FMaterial>& Resource) -> void
	{
		std::vector<FWeakObjectPtr> CompiledAssets;
		while (const auto Id = Resource->GetGameThreadCompilingShaderMapId())
		{
			FinishCompilation(Id);
			ProcessMaterialResults(
				std::numeric_limits<uint32>::max(), {}, CompiledAssets, Resource.get());
		}
		CleanupFinishedShaderMaps();
		if (!CompiledAssets.empty()) AssetPrivate::PublishCompiledAssets(FName("Durin.Shader"), std::move(CompiledAssets));
	}

	auto FShaderCompilingManager::FinishCompilationForObjects(std::span<DObject* const> Objects) -> void
	{
		for (auto* Object : Objects)
			if (auto* Material = Cast<DMaterialInterface>(Object); IsValid(Material))
			{
				if (Material->GetMaterialCompileStatus().HasScheduledEdits())
					RequestMaterialRecompile(*Material);
				const auto Resources = Material->CompilationState.Resources;
				for (const auto& Resource : Resources) Resource->FinishCompilation();
			}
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
		const auto Scope = GPendingShaderReloadScope.exchange(
			EMaterialShaderReloadScope::None, std::memory_order_acq_rel);
		if (Scope == EMaterialShaderReloadScope::Changed)
		{
			FMaterialUpdateContext Updates(FMaterialUpdateContext::EOptions::SkipRecacheStaticPermutations);
			FObjectCacheContext Cache(Updates);
			for (auto& Weak : MaterialReload::TakeAffected())
				if (auto Resource = Weak.lock())
					if (auto* Material = Resource->GetMaterialInterface(); IsValid(Material))
						Material->ReloadResourceShaders(Resource, Scope, Cache);
		}
		else if (Scope == EMaterialShaderReloadScope::All)
		{
			FMaterialUpdateContext Updates(FMaterialUpdateContext::EOptions::SkipRecacheStaticPermutations);
			FObjectCacheContext Cache(Updates);
			ClearMaterialShaderMapLayouts();
			MaterialReload::TakeAffected();
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Material)) continue;
				if (Material->ResolveShaderResourceOwner() == Material && !GetAssetRuntimeConfiguration().RequiresCookedPayload())
				{
					Material->GetDefaultCompilationResource(true);
					for (const auto& [Key, Entry] : Material->ConfiguredRenderProxies)
						Material->GetCompilationResource(Key, true);
				}
				const auto Resources = Material->CompilationState.Resources;
				for (auto& Resource : Resources) Material->ReloadResourceShaders(Resource, Scope, Cache);
			}
		}

		std::vector<FWeakObjectPtr> CompiledAssets;
		ProcessMaterialResults(Params.Deadline ? 64u : std::numeric_limits<uint32>::max(), Params.Deadline, CompiledAssets);
		CleanupFinishedShaderMaps();
		if (!Params.Deadline || std::chrono::steady_clock::now() < *Params.Deadline)
			Private::GetMaterialEditCompileQueue().Process(Private::FMaterialEditCompileQueue::MaxChecks, [&](FWeakObjectPtr Owner) {
				auto* Material = Cast<DMaterialInterface>(Owner.Get());
				if (!IsValid(Material)) return false;
				if (Params.Deadline && std::chrono::steady_clock::now() >= *Params.Deadline) return true;
				auto& Deadline = Material->CompilationState.EditCompileDeadline;
				if (!IsAcceptingMaterialRequests()) Deadline.reset();
				else if (Deadline && std::chrono::steady_clock::now() >= *Deadline) RequestMaterialRecompile(*Material);
				return Material->GetMaterialCompileStatus().HasScheduledEdits();
			});
		AssetPrivate::PublishCompiledAssets(FName("Durin.Shader"), std::move(CompiledAssets));
	}
	auto FShaderCompilingManager::FinishAllCompilation() -> void
	{
		for (;;) {
			FinishMaterialCompilation();
			FinishShaderJobs();
			ProcessAsyncTasks({});
			if (GetNumRemainingAssets() == 0) break;
		}
	}
	auto FShaderCompilingManager::Shutdown() -> void
	{
		{ std::lock_guard Lock(JobMutex); Accepting = false; }
		auto& EditQueue = Private::GetMaterialEditCompileQueue();
		EditQueue.Process(EditQueue.Num(), [](FWeakObjectPtr Owner) {
			if (auto* Material = Cast<DMaterialInterface>(Owner.Get()); IsValid(Material))
				Material->CompilationState.EditCompileDeadline.reset();
			return false;
		});
		if (GetNumRemainingAssets() != 0) FinishAllCompilation();
		CancelAllCompilation();
		FinishMaterialCompilation();
		FinishShaderJobs();
		{
			std::lock_guard Lock(MaterialMutex);
			MaterialStatistics.CanceledRequests += OutstandingMaterialConsumers;
#if DURIN_WITH_EDITOR
			for (auto& [Id, Compilation] : CompilingShaderMaps)
			{
				for (const auto& Resource : Compilation->CompilingMaterialDependencies)
				{
					Resource->GameThreadCompilingShaderMapId = 0;
					Resource->PendingShaderMapLayout.reset();
					Resource->GraphCapture.reset();
					Resource->Outcome = EMaterialCompileState::Canceled;
				}
				Compilation->CompilingMaterialDependencies.clear();
			}
#endif
			ShaderMapsToUpdate.clear();
			OutstandingMaterialConsumers = 0;
		}
		CleanupFinishedShaderMaps();
		FMaterialShaderMap::ClearCache();
		ClearShaderMapPreparations();
	}
	auto FShaderCompilingManager::IsAcceptingMaterialRequests() const -> bool
	{
		return Accepting && IsTaskSchedulerRunning() && FAssetCompilingManager::Get().IsAcceptingRequests();
	}
}
