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
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "IRendererModule.h"
#include "Materials/MaterialRenderProxy.h"
#include "SceneView.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	// Owns immutable receiver geometry.
	struct FPreparedReceiverGeometry
	{
		std::optional<FViewFrustum> CullingFrustum;
		FPreparedStaticMeshView StaticMeshes;
	};

	// Owns one complete directional-shadow preparation and its cascade draws.
	struct FPreparedDirectionalShadow
	{
		const FDirectionalLightSceneProxy* Light = nullptr;
		bool bMainLight = false;
		FPreparedDirectionalShadowView View;
		std::array<FPreparedStaticMeshView,
			DirectionalShadowCascadeCount> StaticMeshes;
	};

	// Owns receiver execution resources separately from immutable logical preparation.
	struct FResolvedReceiverGeometry
	{
		FResolvedStaticMeshView StaticMeshes;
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
		std::array<FInstanceCullingDrawParams, DirectionalShadowCascadeCount> InstanceCulling;
		auto IsEnabled() const -> bool { return Target.Depth != nullptr; }
		std::array<FResolvedStaticMeshView,
			DirectionalShadowCascadeCount> StaticMeshes;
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
		FPreparedReceiverGeometry Receiver;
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
