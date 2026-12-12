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
	struct FViewResourcePreparation;

	struct FAmbientOcclusionPassSettings final
	{
		EGroundTruthAmbientOcclusionQuality Quality = EGroundTruthAmbientOcclusionQuality::FullResolution;
		EGroundTruthAmbientOcclusionDebugMode DebugMode = EGroundTruthAmbientOcclusionDebugMode::Disabled;
	};

	RENDERER_API auto AnalyzeAmbientOcclusionRequest(const FSceneView& View, const FSceneViewRenderOptions& Options,
		bool bProductionDeferred)
		-> std::optional<FAmbientOcclusionPassSettings>;

	RENDERER_API auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry, FViewResourcePreparation& Demand,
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

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion.Evaluate";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
