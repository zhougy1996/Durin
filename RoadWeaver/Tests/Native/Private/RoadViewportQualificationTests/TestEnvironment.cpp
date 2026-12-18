#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::Testing
{
	// Compilation shutdown is terminal. Both surfaces use the same executor and compilers.
	class FRoadViewportEnvironment final : public FAssetEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			ASSERT_FALSE(IsTaskSchedulerRunning());
			Tasks.emplace(FTaskEnvironmentOptions{.bGameThreadExecutor = true});
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			ASSERT_TRUE(FModuleManager::Get().LoadModule("MeshBuilder"));
			InitializeAssetCompilingManager();
			bCompiling = true;
		}

		auto TearDown() -> void override
		{
			if (bCompiling) ShutdownAssetCompilingManager();
			FAssetEnvironment::TearDown();
			Tasks.reset();
			EXPECT_FALSE(IsGameThreadAcceptingTasks());
			EXPECT_FALSE(IsTaskSchedulerRunning());
		}

	private:
		std::optional<FScopedTaskEnvironment> Tasks;
		bool bCompiling = false;
	};

	static TTestEnvironments<FDerivedDataCacheEnvironment, FAuthoredShaderEnvironment, FRoadViewportEnvironment> Environments;
}
