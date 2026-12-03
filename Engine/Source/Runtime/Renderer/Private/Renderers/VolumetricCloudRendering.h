#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneRenderResults.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRendererRDGAllocator;
	class FVolumetricCloudRenderer;
	class FSceneViewState;
	struct FGBufferGraphOutput;
	struct FViewResourcePreparation;
	struct FPreparedDirectionalLight;
	struct FPreparedLighting;
	struct FPreparedVolumetricCloud;
	struct FRendererQualificationPolicy;
	struct FResolvedVolumetricCloud;
	struct FSceneColorGraphOutput;
	struct FSceneRenderTelemetry;
	struct FSceneView;
	struct FSceneViewTemporalContext;

	struct FPreparedCloudSpatial final
	{
		FVolumetricCloudSpatialRenderer::FRouteDecision Decision;
		FVolumetricCloudSpatialRenderer::FExtent Extent;
		bool bTemporalReady = true;
	};

	struct FPreparedVolumetricCloudPasses final
	{
		std::optional<FVolumetricCloudShadowRenderer::FRouteDecision> Shadow;
		std::optional<FPreparedCloudSpatial> Spatial;
	};

	struct FVolumetricCloudPreparationInputs final
	{
		const FSceneView& View;
		const FPreparedVolumetricCloud* Cloud = nullptr;
		std::span<const FPreparedDirectionalLight> DirectionalLights;
		const FResolvedVolumetricCloud* Resolved = nullptr;
		const FRendererQualificationPolicy& Qualification;
		FSceneTextureExtent OutputExtent;
		bool bProductionDeferred = false;
	};

	RENDERER_API auto PrepareVolumetricCloudResources_RenderThread(FRHICommandListImmediate& Commands,
		const FVolumetricCloudPreparationInputs& Inputs, FViewResourcePreparation& Demand, FVolumetricCloudRenderer& Renderer,
		FVolumetricCloudShadowRenderer& ShadowRenderer) -> FPreparedVolumetricCloudPasses;

	struct FVolumetricCloudShadowRecordInputs final
	{
		const FSceneView& View;
		const FPreparedVolumetricCloud* Cloud = nullptr;
		const FPreparedLighting& Lighting;
	};

	struct FVolumetricCloudSpatialPassResources final
	{
		std::optional<FRDGTextureParameter> SceneDepth;
		std::optional<FRDGTextureParameter> SceneDepthCompute;
		std::optional<FRDGTextureParameter> CloudBaseDensity;
		std::optional<FRDGTextureParameter> CloudDetailDensity;
		std::optional<FRDGTextureParameter> CloudWeather;
		std::optional<FRDGTextureParameter> CloudBaseDensityCompute;
		std::optional<FRDGTextureParameter> CloudDetailDensityCompute;
		std::optional<FRDGTextureParameter> CloudWeatherCompute;
		std::optional<FRDGManagedTextureParameter> CloudFragmentOutput;
		std::optional<FRDGTextureParameter> CloudComputeOutput;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FVolumetricCloudSpatialPassParameters final
	{
		TRDGValueRead<FSceneColorPassResult> BaseScene;
		TRDGValueWrite<FVolumetricCloudSpatialPassResult> Completion;
		FVolumetricCloudSpatialPassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FVolumetricCloudCompositePassResources final
	{
		std::optional<FRDGTextureParameter> SceneColor;
		std::optional<FRDGTextureParameter> SceneDepth;
		std::optional<FRDGTextureParameter> CloudBaseDensity;
		std::optional<FRDGTextureParameter> CloudDetailDensity;
		std::optional<FRDGTextureParameter> CloudWeather;
		std::optional<FRDGTextureParameter> CloudShadowVisibility;
		std::optional<FRDGTextureParameter> CloudFragment;
		std::optional<FRDGTextureParameter> CloudCompute;
		std::optional<FRDGManagedTextureParameter> CloudCompositeOutput;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FVolumetricCloudCompositePassParameters final
	{
		TRDGValueRead<FSceneColorPassResult> BaseScene;
		TRDGValueRead<FVolumetricCloudSpatialPassResult> Spatial;
		std::optional<TRDGValueRead<FVolumetricCloudShadowPassResult>> CloudShadow;
		TRDGValueWrite<FSceneColorPassResult> Completion;
		FVolumetricCloudCompositePassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FCloudShadowGraphOutput final
	{
		// Absence means the feature was not requested; no producer pass exists.
		TRDGValueHandle<FVolumetricCloudShadowPassResult> Completion;
		FRDGTextureHandle Visibility;
	};

	// A default handle means the corresponding texture was not imported.
	struct FCloudDensityInputs final
	{
		FRDGTextureHandle BaseDensity;
		FRDGTextureHandle DetailDensity;
		FRDGTextureHandle Weather;
	};

	struct FCloudDensityReads final
	{
		std::optional<FRDGTextureParameter> BaseDensity;
		std::optional<FRDGTextureParameter> DetailDensity;
		std::optional<FRDGTextureParameter> Weather;
	};

	auto DescribeCloudDensityReads(const FCloudDensityInputs& Density, const FRHITexture* BaseDensity,
		const FRHITexture* DetailDensity, const FRHITexture* Weather) -> FCloudDensityReads;

	struct FCloudShadowFeatureInputs final
	{
		FVolumetricCloudShadowRecordInputs Record;
		const FGBufferGraphOutput& GBuffer;
		FRendererRDGAllocator& Allocator;
		FVolumetricCloudShadowRenderer& Renderer;
		const FResolvedVolumetricCloud* Resolved = nullptr;
		FSceneRenderTelemetry& Telemetry;
		const FSceneTextures& SceneTextures;
		FCloudDensityInputs Density;
		const std::optional<FVolumetricCloudShadowRenderer::FRouteDecision>& Prepared;
	};

	struct FVolumetricCloudPassInputs final
	{
		const FSceneView& View;
		const FPreparedVolumetricCloud* Cloud = nullptr;
		FRendererRDGAllocator& Allocator;
		FVolumetricCloudRenderer& Renderer;
		const FResolvedVolumetricCloud* Resolved = nullptr;
		FSceneRenderTelemetry& Telemetry;
		FSceneViewTemporalContext& Temporal;
		FSceneViewState*& ViewState;
		FCloudDensityInputs Density;
		const std::optional<FPreparedCloudSpatial>& Prepared;
		const FSceneColorGraphOutput& BaseScene;
		const FCloudShadowGraphOutput& CloudShadow;
		const FRendererQualificationPolicy& Qualification;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view VolumetricCloudShadowPassName = "Scene.VolumetricCloudShadow";
	auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FCloudShadowFeatureInputs& Inputs)
		-> FCloudShadowGraphOutput;

	inline constexpr std::string_view VolumetricCloudSpatialPassName = "Scene.VolumetricCloudSpatial";
	inline constexpr std::string_view VolumetricCloudCompositePassName = "Scene.VolumetricCloud";
	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput;
} // namespace Durin
