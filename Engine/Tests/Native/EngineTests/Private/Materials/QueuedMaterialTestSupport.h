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
	const auto Before = GetMaterialCompilationStatistics();
	{
		FScopedBusyWorkers Workers;
		ASSERT_TRUE(Workers.Occupy());
		ASSERT_TRUE(RequestMaterialRecompile(*A));
		ASSERT_TRUE(RequestMaterialRecompile(*B));
		ASSERT_TRUE(RequestMaterialRecompile(*Selected));
		ASSERT_TRUE(B->GetMaterialCompileDebugInfo().CacheInfo.bSharedCompilation);
		ASSERT_TRUE(Selected->GetMaterialCompileDebugInfo().CacheInfo.bSharedCompilation);
	}
	FShaderCompilingManager::Get().FinishCompilation(A->GetMaterialResource()->GetGameThreadCompilingShaderMapId());
	ASSERT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, Before.PendingPublicationCount + 3);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Selected);
	ASSERT_TRUE(Selected->GetMaterialCompileStatus().IsCurrent());
	ASSERT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, Before.PendingPublicationCount + 2);
	EXPECT_TRUE(HasPendingMaterialCompilation(*A)); EXPECT_TRUE(HasPendingMaterialCompilation(*B));
	EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount + 2);
	if (Shutdown)
	{
		ShutdownAssetCompilingManager();
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 0u);
	}
	else
	{
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*A);
		EXPECT_FALSE(HasPendingMaterialCompilation(*A)); EXPECT_TRUE(HasPendingMaterialCompilation(*B));
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount + 1);
		FAssetCompilingManager::Get().FinishCompilationForObject(*B);
		ASSERT_TRUE(B->GetMaterialCompileStatus().IsCurrent());
		EXPECT_EQ(A->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount);
		const auto Delivered = GetMaterialCompilationStatistics();
		EXPECT_EQ(Delivered.CompletedRequests, Before.CompletedRequests + 2);
		EXPECT_EQ(Delivered.CanceledRequests, Before.CanceledRequests + 1);
		EXPECT_EQ(Delivered.FailedRequests, Before.FailedRequests);
	}
}
}
