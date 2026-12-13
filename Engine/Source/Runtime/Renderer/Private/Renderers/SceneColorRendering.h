#pragma once

#include "CoreMinimal.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FStaticMeshRenderer;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FSceneColorPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(SingleLayerWater, (FWaterPassUniformBufferRef), MakeWaterPassUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>), MakeBasePassUniformMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FSceneColorFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FSceneColorGraphOutput& BaseScene;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		bool bDeferredSceneColor;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> void;
} // namespace Durin
