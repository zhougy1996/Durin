#pragma once

#include "CoreMinimal.h"
#include "GBufferGraphOutput.h"
#include "RendererAPI.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FInstanceCullingCapture;
	struct FMeshDrawCommandPassSet;
	struct FSceneView;

	BEGIN_RDG_PARAMETERS(FGBufferPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	// Only readbacks need the final result of parallel GBuffer recording.
	struct FGBufferFeedback
	{
		FInstanceCullingCapture* Capture = nullptr;
		FRDGPassHandle Pass;
		bool bDrawsComplete = false;
		auto CanPublish(FRDGBuilder& Graph) const -> bool;
	};

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FGBufferTextures;

	struct FGBufferFeatureInputs final
	{
		const FSceneView& View;
		FViewUniformBufferRef ViewUniform;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniform;
		FMeshDrawCommandPassSet& MeshPasses;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		bool bLoadColors = false;
		FGBufferFeedback* Feedback = nullptr;
	};

	inline constexpr std::string_view GBufferPassName = "Scene.GBuffer";
	auto AddGBufferPasses(FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs)
		-> FGBufferGraphOutput;
} // namespace Durin
