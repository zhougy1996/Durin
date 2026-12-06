#pragma once

#include "CoreMinimal.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "RDG/RDGParameterStruct.h"
#include "Resources/RenderTargetLayouts.h"

namespace Durin
{
	class FEditorAssistanceRenderer;

	template<typename Owner, typename Member>
	auto MakeEditorAssistanceDepthMetadata(const char* Name, uint32 Offset)
	{
		const auto Depth = RenderTargetLayouts::MakeEditorAssistanceOutput().DepthStencilAttachment;
		return MakeRDGAttachmentMetadata<Owner, Member>(Name, Offset,
			Depth.LoadAction, Depth.StoreAction, Depth.FinalAccess);
	}

	BEGIN_RDG_PARAMETERS(FEditorAssistancePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(EditorOutput, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(EditorDepth, (FRDGDepthStencilAttachmentParameter), MakeEditorAssistanceDepthMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FEditorAssistancePassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(OutputReady, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FEditorAssistancePassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FEditorAssistanceFeatureInputs final
	{
		const FSceneView& View;
		const RendererEditorAssistance::FPrepared& Prepared;
		TRDGValueHandle<FSceneColorPassResult> OutputReady;
		FRDGTextureRef Output = nullptr;
		FEditorAssistanceRenderer& Renderer;
		FRDGTextureRef SceneDepth = nullptr;
		bool bPresentOutput;
	};

	inline constexpr std::string_view EditorAssistancePassName = "Scene.EditorAssistance";
	auto AddEditorAssistancePasses(FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs)
		-> void;
} // namespace Durin
