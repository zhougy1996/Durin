#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/GBufferRendering.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FGroundTruthAmbientOcclusionRenderer;
	class FRendererRDGAllocator;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	struct FAmbientOcclusionLightingTextures;
	struct FAmbientOcclusionLightingParameters final
	{
		std::optional<FRDGTextureParameter> Filtered;
		std::optional<FRDGTextureParameter> RawDiagnostic;
		std::optional<FRDGTextureParameter> Resolved;
		std::optional<FRDGTextureParameter> Selector;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
		auto Resolve(const FRDGParameterResolver& Resolver, const FGroundTruthAmbientOcclusionPassResult& Result,
			FRHITexture* White) const -> FAmbientOcclusionLightingTextures;
	};

	struct FAmbientOcclusionGraphOutput final
	{
		std::optional<TRDGValueHandle<FGroundTruthAmbientOcclusionPassResult>> Completion;
		FAmbientOcclusionLightingParameters Lighting;
	};

	struct FAmbientOcclusionFeatureInputs final
	{
		const FSceneView& View;
		const FSceneViewRenderOptions& Options;
		const FGBufferGraphOutput& GBuffer;
		FRendererRDGAllocator& Allocator;
		FGroundTruthAmbientOcclusionRenderer& Renderer;
		FSceneRenderTelemetry& Telemetry;
		FSceneTextureExtent Extent;
		const FSceneFrameFeaturePlan::FAmbientOcclusion& Feature;
	};

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
