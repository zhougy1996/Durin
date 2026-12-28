#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "SceneRenderQualification.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	class FSceneRenderQualificationTests : public ::testing::TestWithParam<const char*>
	{
		Testing::FScopedEnvironmentVariable Execution{"DURIN_RHI_EXECUTION", GetParam()};
	};

	TEST_P(FSceneRenderQualificationTests, CloudDensityAndVisibilityChangeScenePixels)
	{
		Testing::FScopedTaskEnvironment Tasks({.bGameThreadExecutor = true});
		QualifyCloudScene();
	}

	INSTANTIATE_TEST_SUITE_P(ReplayModes, FSceneRenderQualificationTests,
		::testing::Values("inline", "threaded"), [](const auto& Info) { return std::string(Info.param); });
}
