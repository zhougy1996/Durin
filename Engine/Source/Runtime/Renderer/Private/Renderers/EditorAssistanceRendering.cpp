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
	#define DURIN_ATTACHMENT(Field, Result) \
		MakeRDGAttachmentMetadata<FParameters, decltype(FParameters::Field)>( \
			#Field, offsetof(FParameters, Field), ERHIRenderTargetLoadAction::Load, \
			ERHIRenderTargetStoreAction::Store, Result)
	auto FEditorAssistancePassResources::GetRDGParametersMetadata()
		-> const FRDGParametersMetadata*
	{
		using FParameters = FEditorAssistancePassResources;
		static const std::array Members = {
			DURIN_ATTACHMENT(EditorOutputFamily, ERHIAccess::ColorAttachmentReadWrite),
			DURIN_ATTACHMENT(EditorOutputPresent, ERHIAccess::Present),
			DURIN_ATTACHMENT(EditorOutputOffscreen, ERHIAccess::GraphicsShaderRead),
			DURIN_ATTACHMENT(EditorDepth, ERHIAccess::DepthStencilReadWrite)};
		static const auto Metadata = MakeInlineRDGParametersMetadata<
			FParameters>("FEditorAssistancePassResources", Members);
		return &Metadata;
	}
	#undef DURIN_ATTACHMENT

	auto FEditorAssistancePassParameters::GetRDGParametersMetadata()
		-> const FRDGParametersMetadata*
	{
		using FParameters = FEditorAssistancePassParameters;
		static const std::array Members = {
			MakeRDGValueParameterMemberMetadata<FParameters,
				decltype(FParameters::PostProcess), FPostProcessPassResult>(
					"PostProcess", offsetof(FParameters, PostProcess)),
			MakeRDGNestedParameterMemberMetadata<FParameters,
				decltype(FParameters::Resources)>("Resources",
					offsetof(FParameters, Resources),
					FEditorAssistancePassResources::GetRDGParametersMetadata())};
		static const auto Metadata = MakeInlineRDGParametersMetadata<
			FParameters>("FEditorAssistancePassParameters", Members);
		return &Metadata;
	}

	namespace
	{
		auto RecordEditorAssistance(FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView, FRHITexture* OutputTarget,
			FRHITexture* DepthTarget, bool bPresentOutput, bool bFamilyOutput,
			const RendererEditorAssistance::FPrepared& Prepared,
			FEditorAssistanceRenderer& Renderer) -> void;

		auto GetViewportOutput(bool bPresent)
			-> RenderTargetLayouts::EViewportOutput
		{
			return bPresent ? RenderTargetLayouts::EViewportOutput::Present
				: RenderTargetLayouts::EViewportOutput::Offscreen;
		}
	} // namespace

	auto AddEditorAssistancePasses(
		FRDGBuilder& Graph, const FEditorAssistanceFeatureInputs& Inputs) -> void
	{
		if (!Inputs.Prepared.HasDrawableOperation()) return;
		auto* Renderer = &Inputs.Renderer;
		const auto& RecordView = Inputs.View;
		auto* OutputTarget = Inputs.OutputTarget;
		const bool bPresentOutput = Inputs.bPresentOutput;
		const auto& PreparedEditorAssistance = Inputs.Prepared;
		auto Parameters = Graph.AllocParameters<FEditorAssistancePassParameters>();
		Parameters->PostProcess = {.Value = Inputs.PostProcess.Completion};
		const FRDGColorAttachmentParameter Output{
			.Texture = Inputs.PostProcess.Output,
			.Range = {GetTextureAspects(OutputTarget->GetFormat()), 0,
				OutputTarget->GetNumMips(), 0, OutputTarget->GetArraySize()}};
		if (Inputs.bFamilyOutput) Parameters->Resources.EditorOutputFamily = Output;
		else if (bPresentOutput)
			Parameters->Resources.EditorOutputPresent = Output;
		else
			Parameters->Resources.EditorOutputOffscreen = Output;
		Parameters->Resources.EditorDepth = {
			.Texture = Inputs.SceneDepth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		const auto EditorAssistancePass =
			Graph.AddPass(EditorAssistancePassName, ERDGPassType::Graphics, std::move(Parameters),
				[Renderer,
					RecordView = &RecordView, &PreparedEditorAssistance,
					bPresentOutput, bFamilyOutput = Inputs.bFamilyOutput](FRHICommandListImmediate& Commands,
					const FEditorAssistancePassParameters& PassParameters,
					const FRDGParameterResolver& Resolver) {
					const auto& PostProcess = Resolver.ReadValue(
						PassParameters.PostProcess);
					if (PostProcess.Result
						!= ERenderViewResult::Success) return;
					FRHITexture* Output = Resolver.GetColorAttachment(
						bFamilyOutput ? PassParameters.Resources.EditorOutputFamily : PassParameters.Resources.EditorOutputPresent).Texture;
					if (Output == nullptr)
						Output = Resolver.GetColorAttachment(
							PassParameters.Resources.EditorOutputOffscreen).Texture;
					RecordEditorAssistance(
							Commands, *RecordView,
							Output, Resolver.GetDepthStencilAttachment(
								PassParameters.Resources.EditorDepth).Texture,
							bPresentOutput, bFamilyOutput, PreparedEditorAssistance, *Renderer);
				});
		Graph.MarkPassRoot(EditorAssistancePass,
			bPresentOutput ? "present" : "offscreen-output");
	}

	namespace
	{
	auto RecordEditorAssistance(
		FRHICommandListImmediate& CommandList,
		const FSceneView& RenderView,
		FRHITexture* OutputTarget,
		FRHITexture* DepthTarget,
		bool bPresentOutput, bool bFamilyOutput,
		const RendererEditorAssistance::FPrepared& Prepared,
		FEditorAssistanceRenderer& Renderer
	) -> void
	{
		if (!Prepared.HasDrawableOperation()) return;
		const RenderTargetLayouts::EViewportOutput ViewportOutput =
			GetViewportOutput(bPresentOutput);
		FRHIRenderPassInfo EditorAssistancePassInfo{};
		EditorAssistancePassInfo.RenderTargetLayout =
			RenderTargetLayouts::MakeEditorAssistanceOutput(
				ViewportOutput, OutputTarget->GetFormat());
		if (bFamilyOutput)
			EditorAssistancePassInfo.RenderTargetLayout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
				OutputTarget->GetFormat(), ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Load);
		EditorAssistancePassInfo.ColorRenderTargets[0] = OutputTarget;
		EditorAssistancePassInfo.DepthStencilRenderTarget =
			DepthTarget;
		CommandList.BeginRenderPass(
			EditorAssistancePassInfo,
			bPresentOutput ? "EditorAssistancePresentRenderPass" : "EditorAssistanceOffscreenRenderPass"
		);
		Renderer.Draw_RenderThread(
			CommandList,
			RenderView,
			Prepared
		);
		CommandList.EndRenderPass();
	}
	} // namespace
} // namespace Durin
