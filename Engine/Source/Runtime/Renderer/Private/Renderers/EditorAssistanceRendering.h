#pragma once

#include "CoreMinimal.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FEditorAssistanceRenderer;

	struct FEditorAssistancePassResources final
	{
		FRDGColorAttachmentBinding EditorOutput;
		std::optional<FRDGDepthStencilAttachmentParameter> EditorDepth;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FEditorAssistancePassParameters final
	{
		TRDGValueRead<FSceneColorPassResult> OutputReady;
		FEditorAssistancePassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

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
