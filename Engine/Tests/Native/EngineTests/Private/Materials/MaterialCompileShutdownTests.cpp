#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Modules/ModuleManager.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

// Asset compiler shutdown is terminal for the process.
TEST(FMaterialCompileShutdownTests, ShutdownStopsAcceptingMaterialRequests)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	InitializeAssetCompilingManager();
	auto* Material = NewObject<DMaterial>();
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	ShutdownAssetCompilingManager();
	EXPECT_FALSE(IsMaterialCompilationAcceptingRequests());
	MarkAsGarbage(Material);
	CollectGarbage(EObjectFlags::Standalone);
}
