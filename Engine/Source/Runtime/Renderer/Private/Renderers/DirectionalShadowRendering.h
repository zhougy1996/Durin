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

	#define DURIN_SHADOW_RESOURCE_FIELDS(Field) \
		Field(InstanceCulling, (std::array<FInstanceCullingDrawParams, DirectionalShadowCascadeCount>), MakeRDGNestedFieldMetadata) \
		Field(DirectionalShadowOutput, (std::optional<FRDGDepthStencilAttachmentParameter>), MakeRDGAttachmentMetadata, \
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	DURIN_DECLARE_RDG_PARAMETERS(FDirectionalShadowPassResources, RENDERER_API, DURIN_SHADOW_RESOURCE_FIELDS);
	#undef DURIN_SHADOW_RESOURCE_FIELDS

	#define DURIN_SHADOW_PASS_FIELDS(Field) \
		Field(Completion, (TRDGValueWrite<FDirectionalShadowPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FDirectionalShadowPassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FDirectionalShadowPassParameters, RENDERER_API, DURIN_SHADOW_PASS_FIELDS);
	#undef DURIN_SHADOW_PASS_FIELDS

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
