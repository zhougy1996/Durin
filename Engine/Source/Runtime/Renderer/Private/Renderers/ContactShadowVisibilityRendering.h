#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"
#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/SceneRenderResults.h"
#include "Renderers/SceneTextures.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRendererRDGAllocator;
	struct FDirectionalShadowGraphOutput;
	struct FGBufferGraphOutput;
	struct FPreparedDirectionalShadow;
	struct FRendererQualificationPolicy;
	struct FResolvedSceneResources;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	struct FContactShadowRequest final
	{
		FVector3 LightDirection{0.0};
		bool bForceFragment = false;
	};

	RENDERER_API auto AnalyzeContactShadowRequest(const FSceneView& View, const FPreparedDirectionalShadow* Shadow,
		const FRendererQualificationPolicy& Qualification, bool bProductionDeferred) -> std::optional<FContactShadowRequest>;
	auto PrepareContactShadow_RenderThread(FRHICommandListImmediate& Commands, FContactShadowVisibilityRenderer& Renderer,
		const FSceneView& View, FSceneTextureExtent Extent, const std::optional<FContactShadowRequest>& Request)
		-> std::optional<FContactShadowVisibilityRenderer::FRouteDecision>;

	struct FContactShadowGraphOutput final
	{
		// Absence means the feature was not requested; no producer pass exists.
		TRDGValueHandle<FContactShadowVisibilityPassResult> Completion;
		FRDGTextureHandle Visibility;
	};

	struct FContactShadowFeatureInputs final
	{
		const FSceneView& View;
		const FPreparedDirectionalShadow* Shadow;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRendererRDGAllocator& Allocator;
		FContactShadowVisibilityRenderer& Renderer;
		const FDirectionalShadowGraphOutput& DirectionalShadow;
		const FGBufferGraphOutput& GBuffer;
		const std::optional<FContactShadowVisibilityRenderer::FRouteDecision>& Prepared;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view ContactShadowVisibilityPassName = "Scene.ContactShadowVisibility";
	RENDERER_API auto GetContactShadowRDGParametersMetadata(FContactShadowVisibilityRenderer::ERoute Route)
		-> const FRDGParametersMetadata*;
	auto AddContactShadowVisibilityPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FContactShadowFeatureInputs& Inputs)
		-> FContactShadowGraphOutput;
} // namespace Durin
