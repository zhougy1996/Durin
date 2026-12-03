#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneRenderResults.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RendererAPI.h"
#include "RDG/RDGParameterStruct.h"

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

	template<typename Owner, typename Member>
	constexpr auto MakeCloudComputeReadMetadata(const char* Name, uint32 Offset)
	{
		return MakeRDGTextureReadMetadata<Owner, Member, ERDGPassType::Compute>(Name, Offset);
	}

	#define DURIN_CLOUD_SPATIAL_PASS_RESOURCES(Field) \
		Field(SceneDepth, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(SceneDepthCompute, (std::optional<FRDGTextureParameter>), MakeCloudComputeReadMetadata) \
		Field(CloudBaseDensity, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudDetailDensity, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudWeather, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudBaseDensityCompute, (std::optional<FRDGTextureParameter>), MakeCloudComputeReadMetadata) \
		Field(CloudDetailDensityCompute, (std::optional<FRDGTextureParameter>), MakeCloudComputeReadMetadata) \
		Field(CloudWeatherCompute, (std::optional<FRDGTextureParameter>), MakeCloudComputeReadMetadata) \
		Field(CloudFragmentOutput, (std::optional<FRDGManagedTextureParameter>), MakeRDGManagedTextureMetadata, \
			ERHIAccess::GraphicsShaderRead, true, ERHIAccess::GraphicsShaderRead) \
		Field(CloudComputeOutput, (std::optional<FRDGTextureParameter>), MakeRDGComputeTextureWriteMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FVolumetricCloudSpatialPassResources, RENDERER_API, DURIN_CLOUD_SPATIAL_PASS_RESOURCES);
	#undef DURIN_CLOUD_SPATIAL_PASS_RESOURCES

	#define DURIN_CLOUD_SPATIAL_PASS_PARAMETERS(Field) \
		Field(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FVolumetricCloudSpatialPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FVolumetricCloudSpatialPassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FVolumetricCloudSpatialPassParameters, RENDERER_API, DURIN_CLOUD_SPATIAL_PASS_PARAMETERS);
	#undef DURIN_CLOUD_SPATIAL_PASS_PARAMETERS

	#define DURIN_CLOUD_COMPOSITE_PASS_RESOURCES(Field) \
		Field(SceneColor, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(SceneDepth, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudBaseDensity, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudDetailDensity, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudWeather, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudShadowVisibility, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudFragment, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudCompute, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudCompositeOutput, (std::optional<FRDGManagedTextureParameter>), MakeRDGManagedTextureMetadata, \
			ERHIAccess::GraphicsShaderRead, true, ERHIAccess::GraphicsShaderRead)
	DURIN_DECLARE_RDG_PARAMETERS(FVolumetricCloudCompositePassResources, RENDERER_API, DURIN_CLOUD_COMPOSITE_PASS_RESOURCES);
	#undef DURIN_CLOUD_COMPOSITE_PASS_RESOURCES

	#define DURIN_CLOUD_COMPOSITE_PASS_PARAMETERS(Field) \
		Field(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Spatial, (TRDGValueRead<FVolumetricCloudSpatialPassResult>), MakeRDGValueFieldMetadata) \
		Field(CloudShadow, (std::optional<TRDGValueRead<FVolumetricCloudShadowPassResult>>), MakeRDGValueFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FVolumetricCloudCompositePassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FVolumetricCloudCompositePassParameters, RENDERER_API, DURIN_CLOUD_COMPOSITE_PASS_PARAMETERS);
	#undef DURIN_CLOUD_COMPOSITE_PASS_PARAMETERS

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
