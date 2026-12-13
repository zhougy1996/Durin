#pragma once

#include "CoreMinimal.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/DirectionalShadowView.h"

#include "Renderers/SceneRenderGraphTypes.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FDirectionalShadowRenderer;
	struct FPreparedDirectionalShadow;

	BEGIN_RDG_PARAMETERS(FDirectionalShadowPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(SingleLayerWater, (FWaterPassUniformBufferRef), MakeWaterPassUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FDirectionalShadowFeatureInputs final
	{
		const FPreparedDirectionalShadow* ShadowRecord;
		FDirectionalShadowRenderer& Renderer;
		FResolvedSceneResources& Resolved;
	};

	inline constexpr std::string_view DirectionalShadowPassName = "Scene.DirectionalShadow";
	auto AddDirectionalShadowPasses(FRDGBuilder& Graph, const FDirectionalShadowFeatureInputs& Inputs)
		-> FRDGTextureRef;
} // namespace Durin
