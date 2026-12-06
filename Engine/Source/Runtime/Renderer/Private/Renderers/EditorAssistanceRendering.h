#pragma once

#include "CoreMinimal.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	BEGIN_RDG_PARAMETERS(FEditorAssistancePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FEditorAssistanceFeatureInputs final
	{
		const FSceneView& View;
		const RendererEditorAssistance::FPrepared& Prepared;
		FRDGTextureRef Output = nullptr;
		FEditorAssistanceRenderer& Renderer;
		FRDGTextureRef SceneDepth = nullptr;
	};

	inline constexpr std::string_view EditorAssistancePassName = "Scene.EditorAssistance";
	auto AddEditorAssistancePasses(FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs)
		-> void;
} // namespace Durin
