#include "Renderers/SceneColorRendering.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/StaticMeshRenderer.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FSceneColorPassResources)
	DEFINE_RDG_PARAMETERS(FSceneColorPassParameters)

	namespace
	{
		struct FSceneColorRecorder final
		{
			FStaticMeshRenderer& StaticMeshRenderer;
			FSceneRenderTelemetry& Telemetry;
			FResolvedSceneResources& ResolvedSceneResources;

			auto RenderSceneTranslucency_RenderThread(FRHICommandListImmediate&, const FSceneGeometryRecordInputs&) -> void;
		};
	} // namespace

	auto AddSceneColorPasses(
		FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs
	) -> FSceneColorGraphOutput
	{
		if (!Inputs.bDeferredSceneColor) return Inputs.BaseScene;
		FSceneColorRecorder Recorder{Inputs.StaticMeshes, Inputs.Telemetry, Inputs.Resolved};
		const auto RecordInputs = Inputs.Record;
		const auto Failure = Inputs.Failure;
		const auto SceneColorCompletion = Graph.CreateValue<FSceneColorPassResult>(
			"Scene.ColorValue", "scene-color-result"
		);
		auto Parameters = Graph.AllocParameters<FSceneColorPassParameters>();
		Parameters->Resources.InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(Graph);
		Parameters->Resources.LocalLights = GetMeshLocalLightsSRV(Graph, Inputs.Resolved,
			{RendererPrivate::EMeshPipelinePass::SortedTranslucency});
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Completion = {.Value = SceneColorCompletion};
		Parameters->Resources.SceneColorOutput = {
			.Texture = Inputs.BaseScene.Color.Texture,
			.Range = {ERHITextureAspect::Color, 0, 1, 0, 1}
		};
		Parameters->Resources.SceneDepthOutput = {
			.Texture = Inputs.BaseScene.Depth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}
		};
		auto Record = [Recorder, RecordInputs, Failure](FRHICommandListImmediate& Commands, const FSceneColorPassParameters& PassParameters, const FRDGParameterResolver& Resolver) mutable {
			auto& SceneColorResult = Resolver.WriteValue(
				PassParameters.Completion
			);
			const auto& BaseSceneResult = Resolver.ReadValue(
				PassParameters.BaseScene
			);
			SceneColorResult = BaseSceneResult;
			if (!SceneColorResult.IsSuccess()) return;
			if (Failure == ESceneRasterFailure::SortedTranslucency)
			{
				SceneColorResult = {};
				return;
			}
			auto Geometry = RecordInputs;
			Geometry.MeshPassParameters = &PassParameters.Resources.InstanceCulling;
			Recorder.RenderSceneTranslucency_RenderThread(Commands, Geometry);
		};
		const auto TimingSink = GetSortedTranslucencyTimingQuerySink();
		if (TimingSink)
		{
			// Vulkan resets timestamp slots outside native render passes. Keep the
			// same declared attachments and draw callback for the measured pass.
			(void)Graph.AddPass(SceneColorPassName, ERDGPassType::Graphics, Parameters,
				[Record = std::move(Record), TimingSink](FRHICommandListImmediate& Commands,
					const FSceneColorPassParameters& Pass, const FRDGParameterResolver& Resolver) mutable {
					const auto Color = MakeRDGNativeAttachmentBinding(Resolver.GetColorAttachment(Pass.Resources.SceneColorOutput));
					const auto Depth = MakeRDGNativeAttachmentBinding(Resolver.GetDepthStencilAttachment(Pass.Resources.SceneDepthOutput));
					FRHIRenderPassInfo Native;
					Native.RenderTargetLayout.NumColorRenderTargets = 1;
					Native.RenderTargetLayout.ColorAttachments[0].RenderTarget = Color.Layout;
					Native.RenderTargetLayout.bHasDepthStencil = true;
					Native.RenderTargetLayout.DepthStencilAttachment = Depth.Layout;
					Color.BindColor(Native, 0);
					Depth.BindDepthStencil(Native);
					TScopedRendererGPUTimingQuery Timing(Commands, TimingSink);
					Commands.BeginRenderPass(Native, "Scene.Color");
					Record(Commands, Pass, Resolver);
					Commands.EndRenderPass();
					Timing.Commit();
				});
		}
		else
			(void)Graph.AddRasterPass(SceneColorPassName, Parameters, std::move(Record));
		return {.Completion = SceneColorCompletion, .Color = Inputs.BaseScene.Color, .Depth = Inputs.BaseScene.Depth};
	}

	auto FSceneColorRecorder::RenderSceneTranslucency_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneGeometryRecordInputs& Inputs
	) -> void
	{
		check(IsInRenderingThread());
		check(CommandList.IsInsideRenderPass());
		const FSceneView& View = Inputs.View;
		if (View.Settings.Mode.RenderMode != ERenderMode::Lit
			|| View.Settings.Mode.RasterMode != ERasterMode::Solid)
			return;
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
		FMeshDrawCommandStateCache TranslucentBindings;
		for (const FPreparedStaticMeshDraw& Draw :
			 Inputs.Receiver.StaticMeshes.Translucent)
		{
			StaticMeshRenderer.ExecutePreparedDraw_RenderThread(CommandList, Draw,
				ResolvedSceneResources.Receiver.StaticMeshes, {RendererPrivate::EMeshPipelinePass::SortedTranslucency}, &TranslucentBindings, Inputs.MeshPassParameters);
		}
		// Lit opaque/masked sections were already consumed by GBuffer + deferred
		// lighting, so the retained-forward attempted count intentionally does not
		// equal every prepared section as it does in the all-forward finalizer.
		StaticMeshRenderer.FinalizeExecution_RenderThread(
			ResolvedSceneResources.Receiver.StaticMeshes
		);
		++Telemetry.View.Deferred.HybridDeferredEnabledViews;
	}
} // namespace Durin
