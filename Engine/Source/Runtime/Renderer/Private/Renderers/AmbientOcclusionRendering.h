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

	struct FAmbientOcclusionPassResources final
	{
		std::array<std::optional<FRDGTextureParameter>, 3> GBuffer;
		std::optional<FRDGTextureParameter> SceneDepth;
		std::array<std::optional<FRDGManagedTextureParameter>, 4>
			AmbientOcclusionManaged;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FAmbientOcclusionPassParameters final
	{
		TRDGValueRead<FGBufferPassResult> GBufferCompletion;
		TRDGValueWrite<FGroundTruthAmbientOcclusionPassResult> Completion;
		FAmbientOcclusionPassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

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
	auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
