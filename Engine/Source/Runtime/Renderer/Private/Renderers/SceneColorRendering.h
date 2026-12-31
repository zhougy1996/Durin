#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FMeshDrawCommandPassSet;

	BEGIN_RDG_PARAMETERS(FSceneColorPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef))
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams))
		RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>))
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots))
	END_RDG_PARAMETERS();

	struct FSceneColorFeatureInputs final
	{
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		TRDGUniformBufferRef<FBasePassUniformParameters> BasePass;
		const FSceneColorGraphOutput& BaseScene;
		FMeshDrawCommandPassSet& MeshPasses;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> bool;
} // namespace Durin
