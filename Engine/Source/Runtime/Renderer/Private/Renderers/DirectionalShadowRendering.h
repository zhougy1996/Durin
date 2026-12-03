#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/DirectionalShadowView.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/SceneRenderGraphTypes.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FDirectionalShadowRenderer;
	struct FPreparedDirectionalShadow;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FDirectionalShadowPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(InstanceCulling, (std::array<FInstanceCullingDrawParams, DirectionalShadowCascadeCount>), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(DirectionalShadowOutput, (FRDGDepthStencilAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FDirectionalShadowPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FDirectionalShadowPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FDirectionalShadowPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FDirectionalShadowGraphOutput final
	{
		TRDGValueHandle<FDirectionalShadowPassResult> Completion;
		FRDGTextureHandle Shadow;
	};

	struct FDirectionalShadowFeatureInputs final
	{
		const FPreparedDirectionalShadow* ShadowRecord;
		FRDGTextureHandle Shadow;
		FDirectionalShadowRenderer& Renderer;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
	};

	inline constexpr std::string_view DirectionalShadowPassName = "Scene.DirectionalShadow";
	auto AddDirectionalShadowPasses(FRDGBuilder& Graph, const FDirectionalShadowFeatureInputs& Inputs)
		-> FDirectionalShadowGraphOutput;
} // namespace Durin
