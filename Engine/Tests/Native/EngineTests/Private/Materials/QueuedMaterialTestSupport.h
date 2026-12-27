#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Shader/ShaderCompilingManager.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialShaderMap.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
// Keep submissions queued until all consumers have attached. A standard future
// waits without asking the scheduler for replacement workers.
class FScopedBusyWorkers
{
	std::promise<void> Release;

public:
	auto Occupy() -> bool
	{
		const auto Count = GetTaskSchedulerWorkerCount();
		auto Released = Release.get_future().share();
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			std::promise<void> Started;
			auto Ready = Started.get_future();
			Tasks::Launch("HoldWorker", [Started = std::move(Started), Released]() mutable {
				Started.set_value();
				EXPECT_EQ(Released.wait_for(std::chrono::seconds(30)), std::future_status::ready);
			});
			if (Ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready) return false;
		}
		return Count != 0;
	}

	~FScopedBusyWorkers() { Release.set_value(); }
};

inline auto CheckQueuedMaterials(bool Shutdown) -> void
{
	SCOPED_TRACE(Shutdown ? "shutdown before delivery" : "cancel one follower before delivery");
	auto* A = NewObject<DMaterial>();
	auto* B = NewObject<DMaterialInstanceConstant>();
	auto* Selected = NewObject<DMaterialInstanceConstant>();
	struct FRestore
	{
		std::array<DMaterialInterface*, 3> Materials;
		~FRestore()
		{
			FAssetCompilingManager::Get().FinishAllCompilation();
			for (auto* Material : Materials) MarkAsGarbage(Material);
			CollectGarbage(EObjectFlags::Standalone);
		}
	} Restore{{A, B, Selected}};
	A->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(B->SetParentEditorOnly(A));
	ASSERT_TRUE(Selected->SetParentEditorOnly(A));
	FAssetCompilingManager::Get().FinishAllCompilation();
	FMaterialShaderMap::ClearCache();
	std::shared_ptr<FMaterialResource> SelectedPreview, BPreview;
	{
		FScopedBusyWorkers Workers;
		ASSERT_TRUE(Workers.Occupy());
		ASSERT_TRUE(RequestMaterialRecompile(*A));
		const auto& Config = A->GetMaterialResource()->Configuration;
		BPreview = B->RequestPreviewProgramCompile(Config.Quality, Config.FeatureLevel);
		SelectedPreview = Selected->RequestPreviewProgramCompile(Config.Quality, Config.FeatureLevel);
		ASSERT_TRUE(BPreview);
		ASSERT_TRUE(SelectedPreview);
		ASSERT_TRUE(B->HasPendingCompilation());
		ASSERT_TRUE(Selected->HasPendingCompilation());
	}
	FShaderCompilingManager::Get().FinishCompilation(A->GetMaterialResource()->GetGameThreadCompilingShaderMapId());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Selected);
	ASSERT_TRUE(SelectedPreview->GetResourceStatus().IsReady());
	EXPECT_EQ(Selected->GetMaterialResourceStatus().State, EMaterialResourceState::Preparing);
	EXPECT_TRUE(A->HasPendingCompilation()); EXPECT_TRUE(B->HasPendingCompilation());
	if (Shutdown)
	{
		const auto Id = A->GetMaterialResource()->GetShaderMapId();
		ASSERT_TRUE(FMaterialShaderMap::FindId(Id));
		ShutdownAssetCompilingManager();
		EXPECT_FALSE(A->HasPendingCompilation());
		EXPECT_FALSE(B->HasPendingCompilation());
		EXPECT_FALSE(FMaterialShaderMap::FindId(Id));
	}
	else
	{
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*A);
		EXPECT_FALSE(A->HasPendingCompilation()); EXPECT_TRUE(B->HasPendingCompilation());
		FAssetCompilingManager::Get().FinishCompilationForObject(*B);
		ASSERT_TRUE(BPreview->GetResourceStatus().IsReady());
		EXPECT_FALSE(B->GetGameThreadShaderMap());
		EXPECT_EQ(A->GetMaterialResourceStatus().State, EMaterialResourceState::Unrequested);
	}
}
}
