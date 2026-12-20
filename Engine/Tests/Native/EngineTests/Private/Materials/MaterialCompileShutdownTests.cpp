#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "QueuedMaterialTestSupport.h"
#include "Modules/ModuleManager.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

// Asset compiler shutdown is terminal for the process. Keep it in a dedicated
// target so ordinary lifecycle cases can run independently and in any order.
TEST(FMaterialCompileShutdownTests, ShutdownDrainsQueuedMaterials)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	InitializeAssetCompilingManager();
	ASSERT_NO_FATAL_FAILURE(Testing::CheckQueuedMaterials(true));
	const auto Shutdown = GetMaterialCompilationStatistics();
	EXPECT_FALSE(Shutdown.bAcceptingRequests);
	EXPECT_EQ(Shutdown.InFlightCount, 0u);
	EXPECT_EQ(Shutdown.OutstandingConsumerCount, 0u);
	EXPECT_EQ(Shutdown.PendingPublicationCount, 0u);
	EXPECT_EQ(Shutdown.RetainedProgramCount, 0u);
	EXPECT_EQ(Shutdown.RetainedProgramBytes, 0u);
}
