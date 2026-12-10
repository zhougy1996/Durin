#include "SceneRenderQualification.h"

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
