#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"
#include "SceneView.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRendererRDGAllocator;
	struct FGBufferGraphOutput;
	struct FSceneRenderTelemetry;

	RENDERER_API auto AnalyzeAmbientOcclusionRequest(const FSceneView& View,
		bool bProductionDeferred)
		-> std::optional<EGroundTruthAmbientOcclusionQuality>;

	RENDERER_API auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry,
		const std::optional<EGroundTruthAmbientOcclusionQuality>& Request)
		-> std::optional<EGroundTruthAmbientOcclusionQuality>;

	struct FAmbientOcclusionGraphOutput final
	{
		FRDGTextureSRVRef Filtered = nullptr;
		FRDGTextureSRVRef Resolved = nullptr;
		FRDGTextureSRVRef Selector = nullptr;
	};

	struct FAmbientOcclusionFeatureInputs final
	{
		const FSceneView& View;
		const FGBufferGraphOutput& GBuffer;
		FRendererRDGAllocator& Allocator;
		FFullscreenGeometryResources& FullscreenGeometry;
		FSceneRenderTelemetry& Telemetry;
		FSceneTextureExtent Extent;
		const std::optional<EGroundTruthAmbientOcclusionQuality>& Prepared;
	};

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion.Evaluate";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
