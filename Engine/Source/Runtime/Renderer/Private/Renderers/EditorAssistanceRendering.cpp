#include "Renderers/EditorAssistanceRendering.h"
#include "RDG/RDG.h"

#include "RHICommandList.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FEditorAssistancePassResources)

	auto AddEditorAssistancePasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& CommandList, const FEditorAssistanceFeatureInputs& Inputs) -> void
	{
		const auto Request = FEditorAssistanceRenderer::AnalyzeRequest(Inputs.View, Inputs.Output->Desc.Format);
		if (Request.IsEmpty()) return;
		auto Prepared = Inputs.Renderer.Prepare_RenderThread(CommandList, Inputs.View, Request);
		if (!Prepared.HasDrawableOperation()) return;
		auto Parameters = Graph.AllocParameters<FEditorAssistancePassResources>();
		Parameters->RenderTargets[0] = {Inputs.Output, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->RenderTargets.DepthStencil = {
			.Texture = Inputs.SceneDepth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1},
			.Access = ERHIAccess::DepthStencilRead};
		Graph.AddRasterPass(RDG_EVENT_NAME(EditorAssistancePassName), Parameters,
			[&Renderer = Inputs.Renderer, &View = Inputs.View, Prepared = std::move(Prepared)](FRHICommandListImmediate& Commands) {
				Renderer.Draw_RenderThread(Commands, View, Prepared);
			});
	}

} // namespace Durin
