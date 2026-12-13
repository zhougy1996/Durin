#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"

#include "Renderers/DirectionalShadowView.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "IRendererModule.h"
#include "Materials/MaterialRenderProxy.h"
#include "SkyBoxRendering.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/BasePassRendering.h"
#include "SceneView.h"
#include "RDG/RDGParameters.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	// Represents one complete optional sky/environment input.
	struct FPreparedSkyMaterial;
	struct FPreparedEnvironment
	{
		FViewSkyParameters SkyBox;
		FMaterialRenderProxyRef CubeMaterial;
		FTextureRHIRef Texture;
		std::shared_ptr<const FPreparedSkyMaterial> Draw;
	};

	// Owns the command-local packed lighting upload resolved for execution.
	struct FResolvedLighting
	{
		FRHIUniformBufferRange UniformBuffer;
		FBufferRHIRef LocalBuffer;
		FPackedLocalLights PackedLocalLights;
		FLocalLightGrid LocalLightGrid;
		FComputePipelineStateRef GridPipeline;
		bool bDrawLocalLightVolumes = false;
		uint32 NumDirectionalLights = 0;
		FBasePassUniformParameters BasePass;

		auto GetLocalRange() const -> FRHIStorageBufferRange
		{
			return LocalBuffer ? FRHIStorageBufferRange{LocalBuffer, 0, LocalBuffer->GetSize()} : FRHIStorageBufferRange{};
		}
	};

	auto PrepareLightGridPipeline() -> FComputePipelineStateRef;
	void AddLightGridPass(FRDGBuilder& Graph, FRDGBufferRef Buffer, const FResolvedLighting& Lighting);

	// Owns immutable receiver geometry.
	struct FPreparedReceiverGeometry
	{
		std::optional<FViewFrustum> CullingFrustum;
		FPreparedStaticMeshView StaticMeshes;
	};

	// Owns one complete directional-shadow preparation and its cascade draws.
	struct FPreparedDirectionalShadow
	{
		FPreparedDirectionalShadowView View;
		std::array<FPreparedStaticMeshView,
			DirectionalShadowCascadeCount> StaticMeshes;
	};

	// Owns receiver execution resources separately from immutable logical preparation.
	struct FResolvedReceiverGeometry
	{
		FResolvedStaticMeshView StaticMeshes;
	};

	// Owns per-cascade execution resources separately from shadow membership.
	struct FResolvedDirectionalShadow
	{
		bool bEnabled = false;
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
		std::optional<FPreparedEnvironment> Environment;
		FPreparedReceiverGeometry Receiver;
		std::shared_ptr<FOcclusionFeedback> OcclusionFeedback;
		std::optional<FPreparedDirectionalShadow> DirectionalShadow;
		std::optional<FPreparedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
