#include "Renderers/GBufferRendering.h"
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/InstanceCullingReadback.h"
#include "InstanceCullingCapture.h"
#include "RDG/RDGBufferTransfer.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Renderers/MeshDrawCommandPassSet.h"

namespace Durin
{

	namespace
	{
		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			const FMeshDrawCommandPassSet& MeshPasses,
			FGBufferFeedback* Feedback,
			FRHIParallelRenderPassRef CompletePass,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		) -> void
		{
			const FGPUQuerySample GBufferTimingSink =
				RendererSamples::GBuffer.Get();
			TScopedRendererGPUTimingQuery GBufferTiming(
				CommandList, GBufferTimingSink
			);
			const auto& Pass = MeshPasses.Get(RendererPrivate::EMeshPipelinePass::GBuffer);
			auto Publish = [&Pass, Feedback](bool bComplete) {
				if (!bComplete) return;
				const auto& Draws = Pass.GetMeshDrawCommands();
				Feedback->bDrawsComplete = !Draws.empty();
				if (Feedback->Capture)
				{
					const auto& Culling = Pass.GetInstanceCullingContext();
					Feedback->Capture->IndirectDraws = Culling.GetIndirectArgs().size();
					Feedback->Capture->LocalDirectDraws = std::ranges::count_if(Draws,
						[&Culling](const auto& Draw) { return !Draw.bSpline && !Culling.IsIndirect(Draw); });
				}
			};
			if (CompletePass)
			{
				RendererPrivate::FParallelCommandListSet Set(RenderView, CommandList, std::move(CompletePass));
				if (Feedback) Pass.Dispatch(Set, CommandList, OverrideArgs, std::move(Publish));
				else Pass.Dispatch(Set, CommandList, OverrideArgs);
			}
			else
			{
				RendererPrivate::SetViewportAndScissor(CommandList, RenderView.ViewRect);
				const bool bComplete = Pass.Draw(CommandList, OverrideArgs);
				if (Feedback) Publish(bComplete);
			}
			GBufferTiming.Commit();
		}
	}

	DEFINE_RDG_PARAMETERS(FGBufferPassParameters)

	auto FGBufferFeedback::CanPublish(FRDGBuilder& Graph) const -> bool
	{
		if (!Pass) return false;
		Graph.WaitForPassRecording(Pass);
		return bDrawsComplete;
	}

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FGBufferTextures
	{
		const auto [Width, Height] = Extent;
		const auto Create = [&](const char* Name) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)}, Name);
		};
		FGBufferTextures Textures{{Create("Scene.GBuffer.Material"),
			Create("Scene.GBuffer.Normals"), Create("Scene.GBuffer.Surface")}};
		Textures.ModelData = Create("Scene.GBuffer.ModelData");
		return Textures;
	}

	auto AddGBufferPasses(
		FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs) -> FGBufferGraphOutput
	{
		if (!Inputs.SceneTextures.GBuffer) return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		const auto& GBuffer = *Inputs.SceneTextures.GBuffer;
		if (!Inputs.SceneTextures.Color || !Inputs.SceneTextures.Depth
			|| !std::ranges::all_of(GBuffer.Colors, [](auto Color) { return Color != nullptr; }))
		{
			return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		}
		auto& MeshPasses = Inputs.MeshPasses;
		auto& MeshPass = MeshPasses.Get(RendererPrivate::EMeshPipelinePass::GBuffer);
		auto& Culling = MeshPass.GetInstanceCullingContext();

		auto Parameters = Graph.AllocParameters<FGBufferPassParameters>();
		const auto ColorBinding = [](FRDGTextureRef Texture, bool bLoad) {
			return FRDGColorAttachmentBinding{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				bLoad ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		};
		for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
			Parameters->RenderTargets[Index] = ColorBinding(GBuffer.Colors[Index], Inputs.bLoadColors);
		Parameters->RenderTargets[3] = ColorBinding(Inputs.SceneTextures.Color, Inputs.bLoadSceneTextures);
		Parameters->RenderTargets[4] = ColorBinding(GBuffer.ModelData, Inputs.bLoadColors);
		Parameters->RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			Inputs.bLoadSceneTextures ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		Parameters->View = Inputs.ViewUniform;
		auto* Feedback = Inputs.Feedback;
		const bool bReadVisibility = Feedback && Feedback->Capture && Culling.RequestVisibilityReadback();
		auto& DrawParams = Parameters->InstanceCulling;
		if (!MeshPass.BuildRenderingCommands(Graph, DrawParams)) return {};
		Parameters->InstanceCulling.Scene = Inputs.SceneUniform;
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues.fill(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f));
		const auto& Clear = Inputs.View.ClearColor;
		Raster.ColorClearValues[3] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Raster.DepthStencilClearValue = FClearValueBinding(SceneDepthFar, 0u);
		// Decide pass ownership now. Dispatch sizes the child lists at execution time.
		Raster.bManualRenderPass = RendererPrivate::FMeshDrawRecordingPolicy{}.GetTaskCount(MeshPass.GetMaxNumDraws()) >= 2;
		const auto GBufferPass = Graph.AddRasterPass(RDG_EVENT_NAME(GBufferPassName), Parameters,
			[&MeshPasses, &View = Inputs.View, Feedback](
				FRHICommandListImmediate& Commands,
				const FGBufferPassParameters& PassParameters) {
				const auto OverrideArgs = GetMeshDrawCommandOverrideArgs(PassParameters.InstanceCulling);
				RecordGBuffer_RenderThread(
					Commands, View, MeshPasses, Feedback,
					Commands.IsInsideRenderPass() ? nullptr : FRDGBuilder::GetRenderPassInfo(Commands), OverrideArgs);
			}, Raster);
		if (Feedback) Feedback->Pass = GBufferPass;
		if (bReadVisibility && DrawParams.DrawIndirectArgsBuffer)
		{
			auto Query = std::make_shared<FInstanceCullingReadback>();
			auto* Readback = Graph.AllocParameters<FRDGBufferReadbackParameters>();
			Readback->Source = RDGCopySource(DrawParams.DrawIndirectArgsBuffer);
			const auto CopyPass = Graph.AddPass(RDG_EVENT_NAME("GBuffer.InstanceVisibility"), ERDGPassType::Copy, Readback,
				[Query, &Graph, &Culling, &DrawParams, Feedback](
					FRHICommandListImmediate& Commands, const FRDGBufferReadbackParameters& Params) {
					if (!Feedback->CanPublish(Graph)) return Query->Cancel();
					Query->Enqueue(Commands, Params.Source, Culling, DrawParams.Result.IndirectArgs);
				});
			Graph.AddPassDependency(GBufferPass, CopyPass);
			Graph.MarkPassRoot(CopyPass, "Capture GBuffer instance visibility");
			Feedback->Capture->PollVisibility = [Query](FGPUCullingVisibilityCounts& Counts) { return Query->Poll(Counts); };
		}
		return {.bHasDrawCommands = MeshPass.GetMaxNumDraws() != 0, .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
	}
} // namespace Durin
