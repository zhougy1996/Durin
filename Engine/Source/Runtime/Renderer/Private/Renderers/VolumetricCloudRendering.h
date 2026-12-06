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

	BEGIN_RDG_PARAMETERS(FVolumetricCloudSpatialPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(SceneDepth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(SceneDepthCompute, (FRDGTextureParameter), MakeCloudComputeReadMetadata)
		RDG_PARAMETER_FIELD(CloudBaseDensity, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudDetailDensity, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudWeather, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudBaseDensityCompute, (FRDGTextureParameter), MakeCloudComputeReadMetadata)
		RDG_PARAMETER_FIELD(CloudDetailDensityCompute, (FRDGTextureParameter), MakeCloudComputeReadMetadata)
		RDG_PARAMETER_FIELD(CloudWeatherCompute, (FRDGTextureParameter), MakeCloudComputeReadMetadata)
		RDG_PARAMETER_FIELD(CloudFragmentOutput, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
		RDG_PARAMETER_FIELD(CloudComputeOutput, (FRDGTextureParameter), MakeRDGComputeTextureWriteMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FVolumetricCloudSpatialPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FVolumetricCloudSpatialPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FVolumetricCloudSpatialPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FCloudTemporalPassResult
	{
		bool bSpatialValid = false;
		bool bUseHistoryOutput = false;
		bool bCandidatePublished = false;
		bool bHistoryAccepted = false;
	};

	BEGIN_RDG_PARAMETERS(FCloudTemporalPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Spatial, (TRDGValueRead<FVolumetricCloudSpatialPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(CurrentCloud, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(PreviousCloud, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(Candidate, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FCloudTemporalPassResult>), MakeRDGValueFieldMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FVolumetricCloudCompositePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(SceneDepth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudShadowVisibility, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(HistoryOutput, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(SpatialCloud, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudCompositeOutput, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FVolumetricCloudCompositePassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Temporal, (TRDGValueRead<FCloudTemporalPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FVolumetricCloudCompositePassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FCloudShadowGraphOutput final
	{
		// A scheduled shadow is valid when its receiver GBuffer completes.
		FRDGTextureRef Visibility = nullptr;
	};

	// A default handle means the corresponding texture was not imported.
	struct FCloudDensityInputs final
	{
		FRDGTextureRef BaseDensity = nullptr;
		FRDGTextureRef DetailDensity = nullptr;
		FRDGTextureRef Weather = nullptr;
	};

	struct FCloudDensityReads final
	{
		FRDGTextureParameter BaseDensity;
		FRDGTextureParameter DetailDensity;
		FRDGTextureParameter Weather;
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
	inline constexpr std::string_view VolumetricCloudTemporalPassName = "Scene.VolumetricCloudTemporal";
	inline constexpr std::string_view VolumetricCloudCompositePassName = "Scene.VolumetricCloud";
	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput;
} // namespace Durin
