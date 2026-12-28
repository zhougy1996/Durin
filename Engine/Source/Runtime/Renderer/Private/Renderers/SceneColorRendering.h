#pragma once

#include "CoreMinimal.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FStaticMeshRenderer;
	struct FMeshDrawCommandPassSet;
	struct FSceneRenderTelemetry;

	BEGIN_RDG_PARAMETERS(FSceneColorPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>), MakeBasePassUniformMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FSceneColorFeatureInputs final
	{
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		TRDGUniformBufferRef<FBasePassUniformParameters> BasePass;
		const FSceneColorGraphOutput& BaseScene;
		FStaticMeshRenderer& StaticMeshes;
		FMeshDrawCommandPassSet& MeshPasses;
		FSceneRenderTelemetry& Telemetry;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> bool;
} // namespace Durin
