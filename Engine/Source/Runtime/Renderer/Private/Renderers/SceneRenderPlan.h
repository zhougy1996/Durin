#pragma once

#include "CoreMinimal.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	class FDirectionalLightSceneProxy;
	class FRHITexture;
	struct FOcclusionFeedback;

	// Light and projection state. Each cascade writes to its resolved pass.
	struct FPreparedDirectionalShadow
	{
		const FDirectionalLightSceneProxy* Light = nullptr;
		bool bMainLight = false;
		FPreparedDirectionalShadowView View;
	};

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
		std::vector<FPreparedDirectionalShadow> DirectionalShadows;
		auto GetMainShadow() const -> const FPreparedDirectionalShadow*
		{
			return !DirectionalShadows.empty() && DirectionalShadows.front().bMainLight ? &DirectionalShadows.front() : nullptr;
		}
		std::optional<FPreparedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
