#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "SceneRenderQualification.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	TEST(FVolumetricCloudSceneVulkanTests, GPUCullingMatchesDirectAttachmentsOffscreen)
	{
		QualifySceneRenderRoutes(false, true);
	}

	TEST(FVolumetricCloudSceneVulkanTests, EnabledCloudTraversesOffscreenAndPresentRoutes)
	{
		QualifySceneRenderRoutes(true, true);
	}
}
