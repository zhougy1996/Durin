#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "NativeAssetBuildTestSupport.h"
#include "NativeAssetEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"

#include "Asset/AssetCompilingManager.h"

namespace Durin::Testing
{
	class FAssetBuildModuleEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override { LoadAssetBuildModulesForTests(); }
	};

	class FAssetCompilingEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			InitializeAssetCompilingManager();
			bCompiling = true;
		}

		auto TearDown() -> void override
		{
			if (bCompiling)
			{
				auto& Manager = FAssetCompilingManager::Get();
				Manager.FinishAllCompilation();
				EXPECT_EQ(Manager.GetNumRemainingAssets(), 0u);
				ShutdownAssetCompilingManager();
				bCompiling = false;
			}
		}

	private:
		bool bCompiling = false;
	};

	// Drain compilation while shader providers, assets, workers and cache I/O are still available.
	template<class Tasks = FTaskEnvironment, class... Providers>
	using TAssetBuildTestEnvironments = TTestEnvironments<FDerivedDataCacheEnvironment,
		Tasks, FAssetEnvironment, FAssetBuildModuleEnvironment, Providers..., FAssetCompilingEnvironment>;
}
#endif
