#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RHIResources.h"

#include "Renderers/DirectionalShadowView.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/ShadowMapLayout.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "IRendererModule.h"
#include "Materials/MaterialRenderProxy.h"
#include "SceneView.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	// Light and projection state. Each cascade writes to its resolved pass.
	struct FPreparedDirectionalShadow
	{
		const FDirectionalLightSceneProxy* Light = nullptr;
		bool bMainLight = false;
		FPreparedDirectionalShadowView View;
	};

	// Keep the exact allocation selected for this shadow alive through graph setup.
	struct FDirectionalShadowTarget
	{
		FDirectionalShadowMapLayout Layout;
		FTextureRHIRef Depth;
		std::shared_ptr<FRHITextureViewCache> Views;
		FSamplerRHIRef Sampler;
	};

	struct FResolvedDirectionalShadow
	{
		FDirectionalShadowTarget Target;
		struct FCascade
		{
			std::vector<FShadowCasterPacket> Casters;
			FRDGPassHandle DepthPass;
			FMeshDrawCommandPassSet Passes;
			FInstanceCullingDrawParams InstanceCulling;
		};
		std::vector<FCascade> Cascades;
		auto IsEnabled() const -> bool { return Target.Depth != nullptr; }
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

	// Owns cloud bindings that require Renderer resource resolution.
	struct FResolvedVolumetricCloud
	{
		FRHISampler* DensitySampler = nullptr;
		FRHITexture* Weather = nullptr;
	};

	// Command-local owner of immutable feature-bounded logical preparation.
	struct FOcclusionFeedback;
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
