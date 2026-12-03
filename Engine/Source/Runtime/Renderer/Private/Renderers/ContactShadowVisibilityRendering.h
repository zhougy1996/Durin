#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRendererRDGAllocator;
	struct FDirectionalShadowGraphOutput;
	struct FPreparedDirectionalShadow;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	struct FContactShadowGraphOutput final
	{
		// Absence means the feature was not requested; no producer pass exists.
		std::optional<TRDGValueHandle<FContactShadowVisibilityPassResult>> Completion;
		std::optional<FRDGTextureHandle> Visibility;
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
		const FSceneFrameFeaturePlan::FContactVisibility& Feature;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view ContactShadowVisibilityPassName = "Scene.ContactShadowVisibility";
	RENDERER_API auto GetContactShadowRDGParametersMetadata(FContactShadowVisibilityRenderer::ERoute Route)
		-> const FRDGParametersMetadata*;
	auto AddContactShadowVisibilityPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FContactShadowFeatureInputs& Inputs)
		-> FContactShadowGraphOutput;
} // namespace Durin
