#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "NativeAssetBuildTestSupport.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"

#include "Asset/AssetCompilingManager.h"

namespace Durin::Testing
{
	class FAssetBuildEnvironment final : public FAssetEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			Tasks.emplace();
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			LoadAssetBuildModulesForTests();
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
			FAssetEnvironment::TearDown();
			Tasks.reset();
		}

	private:
		std::optional<FScopedTaskEnvironment> Tasks;
		bool bCompiling = false;
	};

	class FAssetBuildModuleEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override { LoadAssetBuildModulesForTests(); }
		auto TearDown() -> void override { ShutdownAssetCompilingManager(); }
	};
}
#endif
