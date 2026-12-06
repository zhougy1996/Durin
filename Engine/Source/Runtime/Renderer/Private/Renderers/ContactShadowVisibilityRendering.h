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
		// Sample only for a GBuffer with rendered geometry. Otherwise lighting uses white.
		FRDGTextureRef Visibility = nullptr;
	};

	struct FContactShadowFeatureInputs final
	{
		const FSceneView& View;
		const FPreparedDirectionalShadow* Shadow;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRendererRDGAllocator& Allocator;
		FContactShadowVisibilityRenderer& Renderer;
		const FGBufferGraphOutput& GBuffer;
		const std::optional<FContactShadowVisibilityRenderer::FRouteDecision>& Prepared;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view ContactShadowVisibilityPassName = "Scene.ContactShadowVisibility";
	RENDERER_API auto GetContactShadowRDGParametersMetadata(FContactShadowVisibilityRenderer::ERoute Route)
		-> const FRDGParametersMetadata*;
	RENDERER_API auto AddContactShadowVisibilityPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FContactShadowFeatureInputs& Inputs)
		-> FContactShadowGraphOutput;
} // namespace Durin
