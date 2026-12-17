#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "SceneRenderQualification.h"

namespace Durin::Testing
{
	static TTestEnvironments<FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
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
