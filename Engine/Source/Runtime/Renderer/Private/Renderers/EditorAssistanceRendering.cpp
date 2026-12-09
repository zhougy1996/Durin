#include "Renderers/EditorAssistanceRendering.h"
#include "RDG/RDG.h"

#include "RHICommandList.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FEditorAssistancePassResources)

	auto AddEditorAssistancePasses(
		FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs) -> void
	{
		if (!Inputs.Prepared.HasDrawableOperation()) return;
		auto Parameters = Graph.AllocParameters<FEditorAssistancePassResources>();
		Parameters->RenderTargets[0] = {Inputs.Output, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->RenderTargets.DepthStencil = {
			.Texture = Inputs.SceneDepth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1},
			.Access = ERHIAccess::DepthStencilRead};
		Graph.AddRasterPass(RDG_EVENT_NAME(EditorAssistancePassName), Parameters,
			[&Renderer = Inputs.Renderer, &View = Inputs.View, &Prepared = Inputs.Prepared](FRHICommandListImmediate& Commands) {
				Renderer.Draw_RenderThread(Commands, View, Prepared);
			});
	}

} // namespace Durin
