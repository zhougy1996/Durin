#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"
#include "SceneView.h"

namespace Durin
{
	struct FViewInfo;
	class FFullscreenGeometryResources;
	class FRendererRDGAllocator;
	struct FGBufferGraphOutput;
	struct FSceneRenderTelemetry;

	struct FAmbientOcclusionPassSettings final
	{
		EGroundTruthAmbientOcclusionQuality Quality = EGroundTruthAmbientOcclusionQuality::FullResolution;
		bool bDiagnostic = false;
		bool bKeepRaw = false;
	};

	RENDERER_API auto AnalyzeAmbientOcclusionRequest(const FSceneView& View,
		bool bProductionDeferred)
		-> std::optional<FAmbientOcclusionPassSettings>;

	RENDERER_API auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry,
		const std::optional<FAmbientOcclusionPassSettings>& Request)
		-> std::optional<FAmbientOcclusionPassSettings>;

	struct FAmbientOcclusionGraphOutput final
	{
		FRDGTextureSRVRef Filtered = nullptr;
		FRDGTextureSRVRef RawDiagnostic = nullptr;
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
		const std::optional<FAmbientOcclusionPassSettings>& Prepared;
	};

	void AddGTAOVisualizationPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FViewInfo& View, const FAmbientOcclusionGraphOutput& AO, FFullscreenGeometryResources& Geometry, FSceneTextureExtent Extent);

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion.Evaluate";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
