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

	#define DURIN_EDITOR_ASSISTANCE_PASS_RESOURCES(Field) \
		Field(EditorOutput, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata) \
		Field(EditorDepth, (std::optional<FRDGDepthStencilAttachmentParameter>), MakeEditorAssistanceDepthMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FEditorAssistancePassResources, RENDERER_API, DURIN_EDITOR_ASSISTANCE_PASS_RESOURCES);
	#undef DURIN_EDITOR_ASSISTANCE_PASS_RESOURCES

	#define DURIN_EDITOR_ASSISTANCE_PASS_PARAMETERS(Field) \
		Field(OutputReady, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FEditorAssistancePassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FEditorAssistancePassParameters, RENDERER_API, DURIN_EDITOR_ASSISTANCE_PASS_PARAMETERS);
	#undef DURIN_EDITOR_ASSISTANCE_PASS_PARAMETERS

	struct FEditorAssistanceFeatureInputs final
	{
		const FSceneView& View;
		const RendererEditorAssistance::FPrepared& Prepared;
		TRDGValueHandle<FSceneColorPassResult> OutputReady;
		FRDGTextureHandle Output;
		FEditorAssistanceRenderer& Renderer;
		FRDGTextureHandle SceneDepth;
		bool bPresentOutput;
	};

	inline constexpr std::string_view EditorAssistancePassName = "Scene.EditorAssistance";
	auto AddEditorAssistancePasses(FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs)
		-> FRDGPassHandle;
} // namespace Durin
