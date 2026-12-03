#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneRenderResults.h"
#include "RendererAPI.h"
#include "RDG/RDGParameters.h"
#include "SceneView.h"

namespace Durin
{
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
		TRDGValueHandle<FGroundTruthAmbientOcclusionPassResult> Completion;
		FAmbientOcclusionLightingParameters Lighting;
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
	};

	inline constexpr std::string_view AmbientOcclusionPassName = "Scene.AmbientOcclusion";
	RENDERER_API auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput;
} // namespace Durin
