#pragma once

#include "CoreMinimal.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	class FRHITexture;
	struct FOcclusionFeedback;

	// Represents one complete optional cloud preparation.
	struct FPreparedVolumetricCloud
	{
		FVolumetricCloudRenderer::FParameters Parameters;
		struct FDensityTextures
		{
			FRHITexture* BaseDensity = nullptr;
			FRHITexture* DetailDensity = nullptr;
			FRHITexture* Weather = nullptr;
		} Textures;
		uint64 HistoryKey = 0;
	};

	// Command-local owner of immutable feature-bounded logical preparation.
	struct FSceneRenderPlan
	{
		FSceneRenderPreparationConfig PreparationConfig;
		std::shared_ptr<FOcclusionFeedback> OcclusionFeedback;
		uint32 OcclusionHistoryHits = 0;
		std::optional<FPreparedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
