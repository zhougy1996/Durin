#include "Renderers/GBufferRendering.h"
#include "Renderers/ViewInfo.h"
#include "GBufferContract.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/RendererRDGAllocator.h"
#include "RDG/RDG.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Renderers/MeshDrawCommandPassSet.h"

namespace Durin
{

	namespace
	{
		auto ReduceGBufferMeshDrawCommandStats(const RendererPrivate::FMeshDrawCommandPassStats& Statistics,
			FStaticMeshRenderObservations& Observations) -> void
		{
			for (const auto& Draw : Statistics.DrawData)
			{
				const bool bSpline = Draw.bSpline;
				(bSpline ? Observations.GBufferSplineAttemptedDraws : Observations.GBufferLocalAttemptedDraws) += Draw.NumSourceDraws;
				if (Draw.bSucceeded) (bSpline ? Observations.GBufferSplineSuccessfulDraws : Observations.GBufferLocalSuccessfulDraws) += Draw.NumSourceDraws;
				else (bSpline ? Observations.GBufferSplineRejectedDraws : Observations.GBufferLocalRejectedDraws) += Draw.NumSourceDraws;
				if (!bSpline && !Draw.bIndirect) Observations.GBufferLocalDirectSubmissions += Draw.NativeSubmissions;
			}
		}

		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			FResolvedSceneResources& ResolvedSceneResources,
			FSceneRenderTelemetry& Telemetry,
			uint32 Width,
			uint32 Height,
			FRHIParallelRenderPassRef CompletePass,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		) -> void
		{
			const FGPUQuerySample GBufferTimingSink =
				RendererSamples::GBuffer.Get();
			TScopedRendererGPUTimingQuery GBufferTiming(
				CommandList, GBufferTimingSink
			);
			auto& ResolvedView = ResolvedSceneResources.Receiver;
			const auto& Pass = std::as_const(ResolvedView).Get(RendererPrivate::EMeshPipelinePass::GBuffer);
			auto* Statistics = ResolvedView.GBufferPassStats;
			if (Statistics) Statistics->DrawData.clear();
			auto Publish = [&ResolvedView, &Telemetry, Statistics, Width, Height](
				RendererPrivate::FMeshDrawCommandPassResult Result) {
				auto& O = ResolvedView.Observations;
				if (Statistics) ReduceGBufferMeshDrawCommandStats(*Statistics, O);
				O.GBufferAttemptedDraws += Result.Attempted; O.GBufferSuccessfulDraws += Result.Successful; O.GBufferRejectedDraws += Result.Rejected;
				O.NativeDrawSubmissions += Result.NativeSubmissions; O.GBufferIndirectSubmissions += Result.IndirectSubmissions;
				if (Statistics)
				{
					O.GBufferLocalSkippedDraws += ResolvedView.GBufferSkippedSources[0];
					O.GBufferSplineSkippedDraws += ResolvedView.GBufferSkippedSources[1];
					O.GBufferSkippedDraws += ResolvedView.GBufferSkippedSources[0] + ResolvedView.GBufferSkippedSources[1];
				}
				check(O.GBufferAttemptedDraws == O.GBufferSuccessfulDraws + O.GBufferRejectedDraws);
				Telemetry.View.GBuffer.GPUCullingIndirectDraws += O.GBufferIndirectSubmissions;
				Telemetry.View.GBuffer.GPUCullingDirectDraws += O.GBufferLocalDirectSubmissions;
				++Telemetry.View.GBuffer.GBufferEnabledViews;
				Telemetry.View.GBuffer.GBufferAttachmentBytes =
					GBufferContract::CalculateTargetBytes(Width, Height);
				Telemetry.View.GBuffer.GBufferAttemptedDraws = O.GBufferAttemptedDraws;
				Telemetry.View.GBuffer.GBufferSuccessfulDraws = O.GBufferSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferRejectedDraws = O.GBufferRejectedDraws;
				Telemetry.View.GBuffer.GBufferSkippedDraws = O.GBufferSkippedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshAttemptedDraws = O.GBufferLocalAttemptedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshSuccessfulDraws = O.GBufferLocalSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshRejectedDraws = O.GBufferLocalRejectedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshSkippedDraws = O.GBufferLocalSkippedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshAttemptedDraws = O.GBufferSplineAttemptedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshSuccessfulDraws = O.GBufferSplineSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshRejectedDraws = O.GBufferSplineRejectedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshSkippedDraws = O.GBufferSplineSkippedDraws;
			};
			if (CompletePass)
			{
				RendererPrivate::FParallelCommandListSet Set(RenderView, CommandList, std::move(CompletePass));
				Pass.Dispatch(Set, CommandList, OverrideArgs, Statistics, std::move(Publish));
			}
			else
			{
				RendererPrivate::SetViewportAndScissor(CommandList, RenderView.ViewRect);
				Publish(Pass.Draw(CommandList, OverrideArgs, nullptr, Statistics));
			}
			GBufferTiming.Commit();
		}
	}

	DEFINE_RDG_PARAMETERS(FGBufferPassParameters)

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FGBufferTextures
	{
		const auto [Width, Height] = Extent;
		const auto Create = [&](const char* Name) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBuffer)}, Name);
		};
		FGBufferTextures Textures{{Create("Scene.GBuffer.Material"),
			Create("Scene.GBuffer.Normals"), Create("Scene.GBuffer.Surface")}};
		Textures.ModelData = Create("Scene.GBuffer.ModelData");
		return Textures;
	}

	auto AddGBufferPasses(
		FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs) -> FGBufferGraphOutput
	{
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		if (!Inputs.GBuffer) return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		const auto& Bindings = *Inputs.GBuffer;
		const auto& GBuffer = Bindings.Textures;
		if (!Inputs.SceneTextures.Color || !Inputs.SceneTextures.Depth
			|| !std::ranges::all_of(GBuffer.Colors, [](auto Color) { return Color != nullptr; }))
		{
			++Inputs.Telemetry.View.GBuffer.GBufferUnavailableViews;
			return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		}
		// Factory classification belongs to the consuming feature, after final draw admission.
		auto& ResolvedMeshes = Inputs.Resolved.Receiver;
		ResolvedMeshes.GBufferPassStats = Inputs.MeshDrawCommandStats.CreatePassStats(RendererPrivate::EMeshPipelinePass::GBuffer);
		Inputs.Telemetry.View.GBuffer.bDetailedDrawStats = ResolvedMeshes.GBufferPassStats != nullptr;
		auto& MeshPass = ResolvedMeshes.Get(RendererPrivate::EMeshPipelinePass::GBuffer);
		ResolvedMeshes.Observations.GBufferExpectedDraws = MeshPass.GetAdmittedDrawCount();
		auto* GPUCullingPlan = MeshPass.GetInstanceCullingContext();
		const auto& DrawParams = Inputs.Resolved.GBufferInstanceCulling;

		auto Parameters = Graph.AllocParameters<FGBufferPassParameters>();
		const auto ColorBinding = [](FRDGTextureRef Texture, bool bLoad) {
			return FRDGColorAttachmentBinding{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				bLoad ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		};
		for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
			Parameters->RenderTargets[Index] = ColorBinding(GBuffer.Colors[Index], Bindings.bLoadColors);
		Parameters->RenderTargets[3] = ColorBinding(Inputs.SceneTextures.Color, Inputs.bLoadSceneTextures);
		Parameters->RenderTargets[4] = ColorBinding(GBuffer.ModelData, Bindings.bLoadColors);
		Parameters->RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			Inputs.bLoadSceneTextures ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		Parameters->View = Inputs.View.GetShaderParameters();
		Parameters->InstanceCulling = Inputs.Resolved.Receiver.GetInstanceCullingDrawParams(
			Graph, Inputs.Resolved.SceneUniformBuffer, DrawParams);
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues.fill(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f));
		const auto& Clear = Inputs.View.ClearColor;
		Raster.ColorClearValues[3] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Raster.DepthStencilClearValue = FClearValueBinding(SceneDepthFar, 0u);
		Raster.bManualRenderPass = RendererPrivate::FMeshDrawRecordingPolicy{}.GetTaskCount(MeshPass.GetMaxNumDraws()) >= 2;
		Raster.bAsyncRecording = Raster.bManualRenderPass;
		const auto GBufferPass = Graph.AddRasterPass(RDG_EVENT_NAME(GBufferPassName), Parameters,
			[&Resolved = Inputs.Resolved,
				&Telemetry = Inputs.Telemetry,
				&View = Inputs.View,
				Width, Height](
				FRHICommandListImmediate& Commands,
				const FGBufferPassParameters& PassParameters) {
				const auto OverrideArgs = GetMeshDrawCommandOverrideArgs(PassParameters.InstanceCulling);
				RecordGBuffer_RenderThread(
					Commands, View, Resolved, Telemetry,
					Width, Height, Commands.IsInsideRenderPass() ? nullptr : FRDGBuilder::GetRenderPassInfo(Commands), OverrideArgs);
			}, Raster);
		ResolvedMeshes.Observations.GBufferPass = GBufferPass;
		if (GPUCullingPlan && GPUCullingPlan->GetCandidateCount() != 0 && Inputs.MeshDrawCommandStats.CollectGPUVisibilityStats())
			Inputs.Telemetry.View.GBuffer.GPUCullingVisibility = Inputs.MeshDrawCommandStats.QueueDrawRDGIndirectArgsReadback(
				Graph, RendererPrivate::EMeshPipelinePass::GBuffer, DrawParams.DrawIndirectArgsBuffer,
				GPUCullingPlan->GetCandidateCount(), GPUCullingPlan->GetArguments(), GBufferPass,
				[Plan = MeshPass.GetInstanceCullingContext()->shared_from_this(), &ResolvedMeshes, &Graph]() {
					return Plan->IsCullingDispatched() && ResolvedMeshes.Observations.CanPublishGBufferFeedback(Graph);
				});
		return {.bHasDrawCommands = MeshPass.GetMaxNumDraws() != 0, .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
	}
} // namespace Durin
