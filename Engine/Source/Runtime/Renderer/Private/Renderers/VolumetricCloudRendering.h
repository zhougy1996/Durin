#pragma once

#include "CoreMinimal.h"
#include "Renderers/ForwardLighting.h"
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
		bool bCompositeReady = false;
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
	constexpr auto MakeCloudTextureAccessMetadata(const char* Name, uint32 Offset)
	{
		return WithRDGShaderBinding(MakeRDGTextureAccessMetadata<Owner, Member>(Name, Offset), ERHIBindingType::Texture);
	}

	template<typename Owner, typename Member>
	constexpr auto MakeCloudGraphicsSRVMetadata(const char* Name, uint32 Offset)
	{
		return MakeRDGTextureSRVMetadata<Owner, Member, ERDGPassType::Graphics>(Name, Offset);
	}

	BEGIN_RDG_PARAMETERS(FVolumetricCloudSpatialPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(BaseDensity, (FRDGTextureAccess), MakeCloudTextureAccessMetadata)
		RDG_PARAMETER_FIELD(DetailDensity, (FRDGTextureAccess), MakeCloudTextureAccessMetadata)
		RDG_PARAMETER_FIELD(WeatherTexture, (FRDGTextureAccess), MakeCloudTextureAccessMetadata)
		RDG_PARAMETER_FIELD(SceneDepth, (FRDGTextureAccess), MakeCloudTextureAccessMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(CloudOutput, (FRDGTextureUAVRef), MakeRDGComputeTextureUAVMetadata, ERDGUse::Write, true)
	END_RDG_PARAMETERS();

	enum class ECloudHistoryStatus : int8 { Unavailable = -1, Rejected, Accepted };

	struct FCloudTemporalGraphOutput
	{
		FRDGTextureRef Cloud;
		ECloudHistoryStatus Status = ECloudHistoryStatus::Unavailable;
	};

	BEGIN_RDG_PARAMETERS(FCloudTemporalPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(CurrentCloud, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(PreviousCloud, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FVolumetricCloudCompositePassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(SceneColorTexture, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(CloudTexture, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(SceneDepthTexture, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(DebugTexture, (FRDGTextureSRVRef), MakeCloudGraphicsSRVMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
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
		FRHICommandListImmediate& Commands;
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
