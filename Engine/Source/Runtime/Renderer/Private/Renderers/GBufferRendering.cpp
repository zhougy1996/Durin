#include "Renderers/GBufferRendering.h"
#include "Renderers/ViewInfo.h"
#include "GBufferContract.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/GBufferDebugRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "RDG/RDG.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Renderers/StaticMeshRenderPreparation.h"

namespace Durin
{

	namespace
	{
		auto ReduceGBufferMeshDrawCommandStats(const RendererPrivate::FMeshDrawCommandPassStats& Statistics,
			FStaticMeshRenderObservations& Observations, std::span<const uint8> Families) -> void
		{
			for (const auto& Draw : Statistics.DrawData)
			{
				require(Draw.SourceDrawIndex < Families.size());
				const bool bSpline = Families[Draw.SourceDrawIndex] != 0;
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
			bool bHasModelData,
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
			auto& ResolvedView = ResolvedSceneResources.Receiver.StaticMeshes;
			const auto& Pass = std::as_const(ResolvedView).GetMeshDrawCommandPass(RendererPrivate::EMeshPipelinePass::GBuffer);
			auto* Statistics = ResolvedView.GBufferPassStats;
			if (Statistics) Statistics->DrawData.clear();
			auto Publish = [&ResolvedView, &Telemetry, Statistics, Width, Height, bHasModelData](
				RendererPrivate::FMeshDrawCommandPassResult Result) {
				auto& O = ResolvedView.Observations;
				if (Statistics) ReduceGBufferMeshDrawCommandStats(*Statistics, O, ResolvedView.GBufferSourceFamilies);
				O.GBufferAttemptedDraws += Result.Attempted; O.GBufferSuccessfulDraws += Result.Successful; O.GBufferRejectedDraws += Result.Rejected;
				O.NativeDrawSubmissions += Result.NativeSubmissions; O.GBufferIndirectSubmissions += Result.IndirectSubmissions;
				O.GBufferLocalSkippedDraws += ResolvedView.GBufferSkippedSources[0]; O.GBufferSplineSkippedDraws += ResolvedView.GBufferSkippedSources[1];
				O.GBufferSkippedDraws += ResolvedView.GBufferSkippedSources[0] + ResolvedView.GBufferSkippedSources[1];
				check(O.GBufferAttemptedDraws == O.GBufferSuccessfulDraws + O.GBufferRejectedDraws);
				Telemetry.View.GBuffer.GPUCullingIndirectDraws += O.GBufferIndirectSubmissions;
				Telemetry.View.GBuffer.GPUCullingDirectDraws += O.GBufferLocalDirectSubmissions;
				++Telemetry.View.GBuffer.GBufferEnabledViews;
				Telemetry.View.GBuffer.GBufferAttachmentBytes =
					GBufferContract::CalculateTargetBytes(Width, Height, bHasModelData);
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

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent, EGBufferLayout Layout) -> FGBufferTextures
	{
		const auto [Width, Height] = Extent;
		const auto Create = [&](const char* Name) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBuffer)}, Name);
		};
		FGBufferTextures Textures{{Create("Scene.GBuffer.Material"),
			Create("Scene.GBuffer.Normals"), Create("Scene.GBuffer.Surface")}};
		if (Layout == EGBufferLayout::WithModelData)
			Textures.ModelData = Create("Scene.GBuffer.ModelData");
		return Textures;
	}

	auto AddGBufferPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FGBufferFeatureInputs& Inputs) -> FGBufferGraphOutput
	{
		const auto& Options = Inputs.Options;
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		if (!Inputs.GBuffer) return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		const auto& Bindings = *Inputs.GBuffer;
		const auto& GBuffer = Bindings.Textures;
		if (!Inputs.SceneTextures.Color || !Inputs.SceneTextures.Depth
			|| !std::ranges::all_of(GBuffer.Colors, [](auto Color) { return Color != nullptr; }))
		{
			++Inputs.Telemetry.View.GBuffer.GBufferUnavailableViews;
			if (Inputs.bIsolatedDeferred) ++Inputs.Telemetry.View.Deferred.DeferredDirectionalUnavailableViews;
			if (Options.GBufferDebugMode != EGBufferDebugMode::Disabled) ++Inputs.Telemetry.View.GBuffer.GBufferDebugFailures;
			return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		}
		// Factory classification belongs to the consuming feature, after final draw admission.
		auto& ResolvedMeshes = Inputs.Resolved.Receiver.StaticMeshes;
		const auto& PreparedMeshes = Inputs.Receiver.StaticMeshes;
		ResolvedMeshes.GBufferPassStats = Inputs.MeshDrawCommandStats.CreatePassStats(RendererPrivate::EMeshPipelinePass::GBuffer);
		Inputs.Telemetry.View.GBuffer.bDetailedDrawStats = ResolvedMeshes.GBufferPassStats != nullptr;
		ResolvedMeshes.GBufferSourceFamilies.assign(ResolvedMeshes.GBufferPassStats ? ResolvedMeshes.Draws.size() : 0, 0);
		ResolvedMeshes.GBufferSkippedSources = {};
		for (uint32 Index = 0; ResolvedMeshes.GBufferPassStats && Index < PreparedMeshes.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedMeshes.GetDraw(Index);
			const uint8 Family = Draw.Command->PipelineKey.VertexDomain == EVertexDeformationDomain::Spline ? 1 : 0;
			ResolvedMeshes.GBufferSourceFamilies[Draw.ResolvedIndex] = Family;
			if (!ResolvedMeshes.Draws[Draw.ResolvedIndex].HasPass(RendererPrivate::EMeshPipelinePass::GBuffer))
				++ResolvedMeshes.GBufferSkippedSources[Family];
		}

		auto& MeshPass = ResolvedMeshes.GetMeshDrawCommandPass(RendererPrivate::EMeshPipelinePass::GBuffer);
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
		if (GBuffer.ModelData) Parameters->RenderTargets[4] = ColorBinding(GBuffer.ModelData, Bindings.bLoadModelData);
		Parameters->RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			Inputs.bLoadSceneTextures ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		Parameters->View = Inputs.View.Settings.Mode.RenderMode == ERenderMode::Lit
			? Inputs.View.GetShaderParameters() : CreateViewUniformBuffer(Graph, Inputs.View, true, Inputs.View.ViewUniformBuffer->WaterData);
		Parameters->InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(
			Graph, Inputs.Resolved.SceneUniformBuffer, DrawParams);
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues.fill(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f));
		const auto& Clear = Inputs.View.ClearColor;
		Raster.ColorClearValues[3] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Raster.DepthStencilClearValue = FClearValueBinding(Inputs.View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f, 0u);
		auto Record = [&Resolved = Inputs.Resolved,
				&Telemetry = Inputs.Telemetry,
				&View = Inputs.View,
				Width, Height](
				FRHICommandListImmediate& Commands,
				const FGBufferPassParameters& PassParameters, FRHIParallelRenderPassRef CompletePass) {
				const auto OverrideArgs = GetMeshDrawCommandOverrideArgs(PassParameters.InstanceCulling);
				RecordGBuffer_RenderThread(
					Commands, View, Resolved, Telemetry,
					PassParameters.RenderTargets[4].Texture != nullptr,
					Width, Height, std::move(CompletePass), OverrideArgs);
			};
		const bool bSplit = RendererPrivate::FMeshDrawRecordingPolicy{}.GetTaskCount(
			static_cast<uint32>(MeshPass.GetMeshDrawCommands().size())) >= 2;
		const auto GBufferPass = bSplit
			? Graph.AddParallelRasterPass(RDG_EVENT_NAME(GBufferPassName), Parameters, Record, Raster)
			: Graph.AddRasterPass(RDG_EVENT_NAME(GBufferPassName), Parameters, [Record](FRHICommandListImmediate& List, const FGBufferPassParameters& P) {
				Record(List, P, {});
			}, Raster);
		if (GPUCullingPlan && GPUCullingPlan->GetCandidateCount() != 0 && Inputs.MeshDrawCommandStats.CollectGPUVisibilityStats())
			Inputs.Telemetry.View.GBuffer.GPUCullingVisibility = Inputs.MeshDrawCommandStats.QueueDrawRDGIndirectArgsReadback(
				Graph, RendererPrivate::EMeshPipelinePass::GBuffer, DrawParams.DrawIndirectArgsBuffer,
				GPUCullingPlan->GetCandidateCount(), GPUCullingPlan->GetArguments(), GBufferPass,
				[Plan = MeshPass.GetInstanceCullingContext()->shared_from_this(), &ResolvedMeshes, &Graph]() {
					return Plan->IsCullingDispatched() && ResolvedMeshes.CanPublishGBufferFeedback(Graph);
				});
		FGBufferGraphOutput Output{.bHasDrawCommands = !MeshPass.GetMeshDrawCommands().empty(), .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		if (UsesBasePassDebugColor(Options.GBufferDebugMode))
		{
			Output.BasePassDebug = AddVisualizeGBufferPass(Graph, Commands, Inputs.FullscreenGeometry, "Scene.BasePassDebug",
				{.View = Inputs.View, .Mode = Inputs.Options.GBufferDebugMode, .Extent = {Width, Height},
				 .GBuffer = &GBuffer, .DebugColor = Inputs.SceneTextures.Color, .Depth = Inputs.SceneTextures.Depth});
		}
		return Output;
	}
} // namespace Durin
