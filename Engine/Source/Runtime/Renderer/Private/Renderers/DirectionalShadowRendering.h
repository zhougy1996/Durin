#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/DirectionalShadowView.h"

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

	struct FDirectionalShadowFeatureInputs final
	{
		const FPreparedDirectionalShadow* ShadowRecord;
		FDirectionalShadowRenderer& Renderer;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		bool bFailLastCascade = false;
	};

	inline constexpr std::string_view DirectionalShadowPassName = "Scene.DirectionalShadow";
	auto AddDirectionalShadowPasses(FRDGBuilder& Graph, const FDirectionalShadowFeatureInputs& Inputs)
		-> FRDGTextureRef;
} // namespace Durin
