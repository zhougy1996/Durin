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
	class FScene;
	struct FViewInfo;
	struct FRendererResources;
	struct FCloudDensityReads;
	struct FSceneColorGraphOutput;
	struct FSceneViewVolumetricCloudStatistics;
	struct FSceneView;
	struct FSceneViewTemporalContext;

	struct FPreparedCloudSpatial final
	{
		FVolumetricCloudSpatialRenderer::FRouteDecision Decision;
		FVolumetricCloudSpatialRenderer::FExtent Extent;
		bool bCompositeReady = false;
		bool bTemporalReady = true;
	};

	struct FVolumetricCloudView final
	{
		FVolumetricCloudSpatialRenderer::FParameters Parameters;
		FRHITexture* BaseDensity = nullptr;
		FRHITexture* DetailDensity = nullptr;
		FRHITexture* Weather = nullptr;
		FRHISampler* DensitySampler = nullptr;
		uint64 HistoryKey = 0;
		std::optional<FVolumetricCloudShadowRenderer::FRouteDecision> Shadow;
		std::optional<FPreparedCloudSpatial> Spatial;

		RENDERER_API auto PrepareRoutes(FRHICommandListImmediate& Commands, const FSceneView& View,
			FVolumetricCloudRenderer& Renderer, FVolumetricCloudShadowRenderer& ShadowRenderer,
			FSceneTextureExtent OutputExtent, bool bHasCloudShadowLight, bool bAllowCompute) -> void;
		RENDERER_API auto ImportDensity(FRDGBuilder& Graph) const -> FCloudDensityReads;
	};

	auto PrepareVolumetricCloudView(FRHICommandListImmediate& Commands, FScene& Scene, const FViewInfo& View,
		FRendererResources& Resources, FSceneTextureExtent OutputExtent, bool bAllowCompute)
		-> std::optional<FVolumetricCloudView>;

	enum class ECloudHistoryStatus : int8 { Unavailable = -1, Rejected, Accepted };

	struct FCloudTemporalGraphOutput
	{
		FRDGTextureRef Cloud;
		ECloudHistoryStatus Status = ECloudHistoryStatus::Unavailable;
	};

	struct FCloudShadowGraphOutput final
	{
		FCloudShadowProjection Projection{};
		FRDGTextureRef Visibility = nullptr;
	};

	struct FCloudDensityReads final
	{
		FRDGTextureParameter BaseDensity;
		FRDGTextureParameter DetailDensity;
		FRDGTextureParameter Weather;
	};

	struct FCloudShadowFeatureInputs final
	{
		const FSceneView& View;
		const FVolumetricCloudView& Cloud;
		FVector3f LightDirection;
		FRendererRDGAllocator& Allocator;
		FVolumetricCloudShadowRenderer& Renderer;
		FSceneViewVolumetricCloudStatistics& Statistics;
		FCloudDensityReads Density;
	};

	struct FVolumetricCloudPassInputs final
	{
		const FSceneView& View;
		FRHICommandListImmediate& Commands;
		const FVolumetricCloudView* Cloud = nullptr;
		FRendererRDGAllocator& Allocator;
		FVolumetricCloudRenderer& Renderer;
		FSceneViewVolumetricCloudStatistics& Statistics;
		FSceneViewTemporalContext& Temporal;
		FSceneViewState* ViewState;
		FCloudDensityReads Density;
		const FSceneColorGraphOutput& BaseScene;
		FRDGTextureRef DebugShadowMap = nullptr;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view VolumetricCloudShadowPassName = "Scene.VolumetricCloudShadow";
	RENDERER_API auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FCloudShadowFeatureInputs& Inputs)
		-> FCloudShadowGraphOutput;

	inline constexpr std::string_view VolumetricCloudSpatialPassName = "Scene.VolumetricCloudSpatial";
	inline constexpr std::string_view VolumetricCloudTemporalPassName = "Scene.VolumetricCloudTemporal";
	inline constexpr std::string_view VolumetricCloudCompositePassName = "Scene.VolumetricCloud";
	RENDERER_API auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput;
} // namespace Durin
