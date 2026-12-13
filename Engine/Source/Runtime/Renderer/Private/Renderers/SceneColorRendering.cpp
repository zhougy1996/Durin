#include "Renderers/SceneColorRendering.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/StaticMeshRenderer.h"

#include "Renderers/SceneRendererProfiling.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FSceneColorPassResources)

	namespace
	{
		BEGIN_RDG_PARAMETERS(FTranslucencyTimestampParameters)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FTranslucencyTimestampParameters)

	} // namespace

	auto AddSceneColorPasses(
		FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs
	) -> void
	{
		if (!Inputs.bDeferredSceneColor) return;
		auto Parameters = Graph.AllocParameters<FSceneColorPassResources>();
		Parameters->View = Inputs.Record.View.GetShaderParameters();
		if (std::as_const(Inputs.Resolved.Receiver.StaticMeshes).GetMeshDrawCommandPass(RendererPrivate::EMeshPipelinePass::SortedTranslucency).UsesWaterData())
			Parameters->SingleLayerWater = Inputs.Resolved.WaterDataUniformBuffer;
		Parameters->InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(
			Graph, Inputs.Resolved.SceneUniformBuffer);
		Parameters->BasePass = CreateBasePassUniformBuffer(Graph, Inputs.Resolved,
			{RendererPrivate::EMeshPipelinePass::SortedTranslucency});
		Parameters->RenderTargets[0] = {
			.Texture = Inputs.BaseScene.Color.Texture,
			.Range = {ERHITextureAspect::Color, 0, 1, 0, 1}
		};
		Parameters->RenderTargets.DepthStencil = {
			.Texture = Inputs.BaseScene.Depth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}
		};
		const auto TimingSink = RendererSamples::SortedTranslucency.Get();
		const auto Query = TimingSink && ShouldSampleRHIGPUTiming() ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
		std::optional<FRDGPassHandle> BeginTiming;
		if (Query)
		{
			// Vulkan resets the timestamp slots at Begin, outside the raster pass.
			BeginTiming = Graph.AddPass(RDG_EVENT_NAME("Scene.Color.BeginTiming"), ERDGPassType::Graphics,
				Graph.AllocParameters<FTranslucencyTimestampParameters>(), [Query](FRHICommandListImmediate& Cmd) {
					Cmd.BeginGPUTimingQuery(Query);
				});
		}
		const auto* Params = &Parameters.Get();
		const auto Translucency = Graph.AddRasterPass(RDG_EVENT_NAME(SceneColorPassName), Parameters,
			[Params, &View = Inputs.Record.View, &Translucent = Inputs.Record.Receiver.StaticMeshes.Translucent, &StaticMeshRenderer = Inputs.StaticMeshes,
			 &Meshes = Inputs.Resolved.Receiver.StaticMeshes, &Stats = Inputs.Telemetry.View.Deferred](FRHICommandListImmediate& CommandList) {
				if (View.Settings.Mode.RenderMode != ERenderMode::Lit
					|| View.Settings.Mode.RasterMode != ERasterMode::Solid)
					return;
				RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
				FMeshDrawCommandStateCache TranslucentBindings;
				for (const FPreparedStaticMeshDraw& Draw : Translucent)
				{
					StaticMeshRenderer.ExecutePreparedDraw_RenderThread(CommandList, Draw,
						Meshes, RendererPrivate::EMeshPipelinePass::SortedTranslucency, &TranslucentBindings, &Params->InstanceCulling);
				}
				// Lit opaque/masked sections were already consumed by GBuffer + deferred
				// lighting, so the retained-forward attempted count intentionally does not
				// equal every prepared section as it does in the all-forward finalizer.
				StaticMeshRenderer.FinalizeExecution_RenderThread(Meshes);
				++Stats.HybridDeferredEnabledViews;
			});
		if (BeginTiming)
		{
			const auto EndTiming = Graph.AddPass(RDG_EVENT_NAME("Scene.Color.EndTiming"), ERDGPassType::Graphics,
				Graph.AllocParameters<FTranslucencyTimestampParameters>(), [Query, TimingSink](FRHICommandListImmediate& Cmd) {
					Cmd.EndGPUTimingQuery(Query);
					TimingSink(Query);
				});
			Graph.AddPassDependency(*BeginTiming, Translucency);
			Graph.AddPassDependency(Translucency, EndTiming);
			Graph.MarkPassRoot(EndTiming, "Sorted translucency timing");
		}
	}
} // namespace Durin
