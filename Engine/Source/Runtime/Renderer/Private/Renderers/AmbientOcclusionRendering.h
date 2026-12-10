#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"
#include "SceneView.h"

namespace Durin
{
	class FRHITextureReadback;
	class FGroundTruthAmbientOcclusionRenderer;
	class FRendererRDGAllocator;
	struct FGBufferGraphOutput;
	struct FRendererQualificationPolicy;
	struct FSceneRenderTelemetry;
	struct FViewResourcePreparation;

	struct FAmbientOcclusionPassSettings final
	{
		EGroundTruthAmbientOcclusionQuality Quality = EGroundTruthAmbientOcclusionQuality::FullResolution;
		EGroundTruthAmbientOcclusionDebugMode DebugMode = EGroundTruthAmbientOcclusionDebugMode::Disabled;
	};

	RENDERER_API auto AnalyzeAmbientOcclusionRequest(const FSceneView& View, const FSceneViewRenderOptions& Options,
		const FRendererQualificationPolicy& Qualification, bool bProductionDeferred)
		-> std::optional<FAmbientOcclusionPassSettings>;

	auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FGroundTruthAmbientOcclusionRenderer& Renderer, FViewResourcePreparation& Demand,
		const FRendererQualificationPolicy& Qualification, const std::optional<FAmbientOcclusionPassSettings>& Request)
		-> std::optional<FAmbientOcclusionPassSettings>;

	struct FAmbientOcclusionGraphOutput final
	{
		FRDGTextureSRVRef Filtered = nullptr;
		FRDGTextureSRVRef RawDiagnostic = nullptr;
		FRDGTextureSRVRef Resolved = nullptr;
		FRDGTextureSRVRef Selector = nullptr;
	};

	struct FAmbientOcclusionReadbacks final
	{
		std::shared_ptr<FRHITextureReadback> Raw;
		std::shared_ptr<FRHITextureReadback> Filtered;
	};

	struct FAmbientOcclusionFeatureInputs final
	{
		const FSceneView& View;
		const FGBufferGraphOutput& GBuffer;
		FRendererRDGAllocator& Allocator;
		FGroundTruthAmbientOcclusionRenderer& Renderer;
		FSceneRenderTelemetry& Telemetry;
		FSceneTextureExtent Extent;
		const std::optional<FAmbientOcclusionPassSettings>& Prepared;
		const FAmbientOcclusionReadbacks* Readbacks = nullptr;
	};

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion.Evaluate";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
