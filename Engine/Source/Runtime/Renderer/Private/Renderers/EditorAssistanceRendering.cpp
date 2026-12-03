#include "Renderers/EditorAssistanceRendering.h"
#include "RDG/RDG.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"

namespace Durin
{
	DURIN_DEFINE_RDG_PARAMETERS(FEditorAssistancePassResources)
	DURIN_DEFINE_RDG_PARAMETERS(FEditorAssistancePassParameters)

	auto AddEditorAssistancePasses(
		FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs) -> FRDGPassHandle
	{
		if (!Inputs.Prepared.HasDrawableOperation()) return {};
		auto* Renderer = &Inputs.Renderer;
		const auto& RecordView = Inputs.View;
		const bool bPresentOutput = Inputs.bPresentOutput;
		const auto& PreparedEditorAssistance = Inputs.Prepared;
		auto Parameters = Graph.AllocParameters<FEditorAssistancePassParameters>();
		Parameters->OutputReady = {Inputs.OutputReady};
		Parameters->Resources.EditorOutput = {Inputs.Output, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.EditorDepth = {
			.Texture = Inputs.SceneDepth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		return Graph.AddPass(EditorAssistancePassName, ERDGPassType::Graphics, std::move(Parameters),
			[Renderer,
				RecordView = &RecordView, &PreparedEditorAssistance,
				bPresentOutput](FRHICommandListImmediate& Commands,
				const FEditorAssistancePassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) {
				if (!Resolver.ReadValue(PassParameters.OutputReady).IsSuccess()) return;
				const auto Color = Resolver.GetColorAttachment(PassParameters.Resources.EditorOutput);
				FRHIRenderPassInfo PassInfo{};
				PassInfo.RenderTargetLayout = RenderTargetLayouts::MakeEditorAssistanceOutput(Color.Texture->GetFormat());
				PassInfo.ColorRenderTargets[0] = Color.Texture;
				PassInfo.DepthStencilRenderTarget = Resolver.GetDepthStencilAttachment(PassParameters.Resources.EditorDepth).Texture;
				Commands.BeginRenderPass(PassInfo, bPresentOutput ? "EditorAssistancePresentRenderPass" : "EditorAssistanceOffscreenRenderPass");
				Renderer->Draw_RenderThread(Commands, *RecordView, PreparedEditorAssistance);
				Commands.EndRenderPass();
			});
	}

} // namespace Durin
