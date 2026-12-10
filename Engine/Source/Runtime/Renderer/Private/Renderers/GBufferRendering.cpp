#include "Renderers/GBufferRendering.h"
#include "RDG/RDGTextureTransfer.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/GBufferDebugRenderer.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"

#include "Renderers/SceneRenderingService.h"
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
		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			FResolvedSceneResources& Resolved,
			FSceneRenderTelemetry& Telemetry,
			FStaticMeshRenderer& StaticMeshRenderer,
			bool bHasModelData,
			const FSceneViewRenderOptions& Options,
			uint32 Width,
			uint32 Height,
			FRHIParallelRenderPassRef CompletePass,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		)
			-> void;
	}

	DEFINE_RDG_PARAMETERS(FGBufferPassParameters)

	BEGIN_RDG_PARAMETERS(FGBufferDepthCaptureParameters)
		RDG_PARAMETER_FIELD(Depth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FGBufferDepthCaptureParameters)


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

	auto QueueGBufferInstanceCulling(FInstanceCullingManager& CullingManager, const FPreparedReceiverGeometry& Receiver,
		FResolvedSceneResources& Resolved, FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute,
		bool bObserveVisibility, EGPUCullingFailure Failure) -> void
	{
		const auto CullingMode = Resolved.GBufferInstanceCullingMode;
		const bool bUseGPUCulling = CullingMode == EInstanceCullingMode::Enabled;
		size_t OverflowCandidates = 0;
		FInstanceCullingAdmissionDiagnostics Admission;
		auto& MeshPass = Resolved.Receiver.StaticMeshes.GetMeshDrawCommandPass({RendererPrivate::EMeshPipelinePass::GBuffer});
		bool bHasGPUCandidates = false;
		if (bUseGPUCulling)
		{
			check(Resolved.InstanceCullingViewId);
			const auto ViewId = *Resolved.InstanceCullingViewId;
			const auto Sources = RendererPrivate::BuildMeshDrawCommandCullingPayloads(Receiver.StaticMeshes,
				Resolved.Receiver.StaticMeshes, {RendererPrivate::EMeshPipelinePass::GBuffer});
			bHasGPUCandidates = MeshPass.SetupDrawCommands(CullingManager, ViewId, Sources,
				&OverflowCandidates, Failure == EGPUCullingFailure::MetadataBudget ? 0 : FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
		}
		Telemetry.GPUCullingPolicyDisabledViews += CullingMode == EInstanceCullingMode::Disabled ? 1u : 0u;
		Telemetry.GPUCullingBelowThresholdCandidates += Admission.BelowThresholdCandidates;
		Telemetry.GPUCullingIncompatibleCandidates += Admission.IncompatibleCandidates;
		Telemetry.GPUCullingPreparationUnavailableCandidates += Admission.PreparationUnavailableCandidates;
		Telemetry.GPUCullingOverflowCandidates +=
			OverflowCandidates;
		if (CullingMode != EInstanceCullingMode::Disabled) ++Telemetry.GPUCullingRequestedViews;
		switch (CullingMode)
		{
		case EInstanceCullingMode::Unsupported: ++Telemetry.GPUCullingUnsupportedViews; break;
		case EInstanceCullingMode::ResourcesUnavailable: ++Telemetry.GPUCullingResourcesUnavailableViews; break;
		case EInstanceCullingMode::Enabled:
			if (!bHasGPUCandidates) ++Telemetry.GPUCullingNoEligibleGroupViews;
			break;
		case EInstanceCullingMode::Disabled: break;
		}
		if (auto* Context = MeshPass.GetInstanceCullingContext())
			CullingManager.AddBatch(*Context, Telemetry, Resolved.GBufferInstanceCulling, bAsyncCompute, bObserveVisibility, Failure);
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
		ResolvedMeshes.GBufferPassStats = Inputs.MeshDrawCommandStats.CreatePassStats({RendererPrivate::EMeshPipelinePass::GBuffer});
		Inputs.Telemetry.View.GBuffer.bDetailedDrawStats = ResolvedMeshes.GBufferPassStats != nullptr;
		ResolvedMeshes.GBufferSourceFamilies.assign(ResolvedMeshes.GBufferPassStats ? ResolvedMeshes.Draws.size() : 0, 0);
		ResolvedMeshes.GBufferSkippedSources = {};
		for (uint32 Index = 0; ResolvedMeshes.GBufferPassStats && Index < PreparedMeshes.GetNumSections(); ++Index)
		{
			const auto& Draw = PreparedMeshes.GetDraw(Index);
			const uint8 Family = Draw.Command->PipelineKey.VertexDomain == EVertexDeformationDomain::Spline ? 1 : 0;
			ResolvedMeshes.GBufferSourceFamilies[Draw.ResolvedIndex] = Family;
			if (!ResolvedMeshes.Draws[Draw.ResolvedIndex].Pipelines.contains({RendererPrivate::EMeshPipelinePass::GBuffer}))
				++ResolvedMeshes.GBufferSkippedSources[Family];
		}

		auto& MeshPass = ResolvedMeshes.GetMeshDrawCommandPass({RendererPrivate::EMeshPipelinePass::GBuffer});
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
		Parameters->InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(
			Graph, Inputs.Resolved.SceneUniformBuffer, DrawParams);
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues.fill(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f));
		const auto& Clear = Inputs.View.ClearColor;
		Raster.ColorClearValues[3] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Raster.DepthStencilClearValue = FClearValueBinding(Inputs.View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f, 0u);
		auto Record = [&StaticMeshes = Inputs.StaticMeshes,
				&Resolved = Inputs.Resolved,
				&Telemetry = Inputs.Telemetry,
				&View = Inputs.View, &Options,
				Width, Height](
				FRHICommandListImmediate& Commands,
				const FGBufferPassParameters& PassParameters, FRHIParallelRenderPassRef CompletePass) {
				const auto OverrideArgs = GetMeshDrawCommandOverrideArgs(PassParameters.InstanceCulling);
				RecordGBuffer_RenderThread(
					Commands, View, Resolved, Telemetry,
					StaticMeshes, PassParameters.RenderTargets[4].Texture != nullptr,
					Options, Width, Height, std::move(CompletePass), OverrideArgs);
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
				Graph, {RendererPrivate::EMeshPipelinePass::GBuffer}, DrawParams.DrawIndirectArgsBuffer,
				GPUCullingPlan->GetCandidateCount(), GPUCullingPlan->GetArguments(), GBufferPass,
				[Plan = MeshPass.GetInstanceCullingContext()->shared_from_this(), &ResolvedMeshes]() {
					return Plan->IsCullingDispatched() && ResolvedMeshes.CanPublishGBufferFeedback();
				});
		const auto Capture = GetGBufferCaptureSink();
		const auto CaptureModelData = GetGBufferModelDataCaptureSink();
		if (Capture || CaptureModelData)
		{
			std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 5> Sources{};
			const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
			if (Capture)
			{
				for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
					Sources[Index] = {GBuffer.Colors[Index], ColorRange};
				Sources[3] = {Inputs.SceneTextures.Color, ColorRange};
			}
			if (CaptureModelData && GBuffer.ModelData)
				Sources[4] = {GBuffer.ModelData, ColorRange};
			AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Scene.CaptureGBuffer"), Sources,
				[Capture, CaptureModelData](FRHICommandListImmediate& Commands, const auto& Resolved) {
					const auto& [Material, Normals, Surface, Color, ModelData] = Resolved;
					if (Capture) Capture(Commands, Material.Texture, Normals.Texture, Surface.Texture, Color.Texture);
					if (CaptureModelData) CaptureModelData(Commands, ModelData.Texture);
				});
		}
		if (const auto CaptureDepth = GetGBufferDepthCaptureSink())
		{
			auto Reads = Graph.AllocParameters<FGBufferDepthCaptureParameters>();
			Reads->Depth = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
			const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Scene.CaptureGBufferDepth"), ERDGPassType::Graphics, Reads,
				[CaptureDepth](FRHICommandListImmediate& Commands, const FGBufferDepthCaptureParameters& P) {
					CaptureDepth(Commands, P.Depth.Texture->GetRHI());
				});
			Graph.MarkPassRoot(Pass, "GBuffer depth capture");
		}
		if (GetGBufferTimingQuerySink())
			Graph.MarkPassRoot(GBufferPass, "GBuffer qualification observation");
		FGBufferGraphOutput Output{.bHasDrawCommands = !MeshPass.GetMeshDrawCommands().empty(), .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		if (FGBufferDebugRenderer::UsesBasePassColor(Options.GBufferDebugMode))
		{
			Output.BasePassDebug = Inputs.DebugRenderer.AddPass(Graph, Commands, "Scene.BasePassDebug",
				{.View = Inputs.View, .Mode = Inputs.Options.GBufferDebugMode, .Extent = {Width, Height},
				 .GBuffer = &GBuffer, .DebugColor = Inputs.SceneTextures.Color, .Depth = Inputs.SceneTextures.Depth,
				 .bFailUniform = Inputs.bFailDebugUniform});
		}
		return Output;
	}

	namespace
	{
		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			FResolvedSceneResources& ResolvedSceneResources,
			FSceneRenderTelemetry& Telemetry,
			FStaticMeshRenderer& StaticMeshRenderer,
			bool bHasModelData,
			const FSceneViewRenderOptions& Options,
			uint32 Width,
			uint32 Height,
			FRHIParallelRenderPassRef CompletePass,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		) -> void
		{
			const FGBufferTimingQuerySink GBufferTimingSink =
				GetGBufferTimingQuerySink();
			TScopedRendererGPUTimingQuery GBufferTiming(
				CommandList, GBufferTimingSink
			);
			if (!CompletePass) RendererPrivate::SetViewportAndScissor(CommandList, RenderView.ViewRect);
			StaticMeshRenderer.ExecuteGBuffer_RenderThread(
				CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
				RenderView, std::move(CompletePass),
				OverrideArgs
			);
			if (Options.bEnableGPUCulling)
			{
				const auto& Submissions = ResolvedSceneResources.Receiver.StaticMeshes.Observations;
				Telemetry.View.GBuffer.GPUCullingIndirectDraws += Submissions.GBufferIndirectSubmissions;
				Telemetry.View.GBuffer.GPUCullingDirectDraws += Submissions.GBufferLocalDirectSubmissions;
			}
			GBufferTiming.Commit();
			++Telemetry.View.GBuffer.GBufferEnabledViews;
			Telemetry.View.GBuffer.GBufferAttachmentBytes =
				FGBufferRenderer::CalculateTargetBytes(Width, Height, bHasModelData);
			Telemetry.View.GBuffer.GBufferAttemptedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferAttemptedDraws;
			Telemetry.View.GBuffer.GBufferSuccessfulDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSuccessfulDraws;
			Telemetry.View.GBuffer.GBufferRejectedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferRejectedDraws;
			Telemetry.View.GBuffer.GBufferSkippedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSkippedDraws;
			Telemetry.View.GBuffer.GBufferStaticMeshAttemptedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalAttemptedDraws;
			Telemetry.View.GBuffer.GBufferStaticMeshSuccessfulDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalSuccessfulDraws;
			Telemetry.View.GBuffer.GBufferStaticMeshRejectedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalRejectedDraws;
			Telemetry.View.GBuffer.GBufferStaticMeshSkippedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalSkippedDraws;
			Telemetry.View.GBuffer.GBufferSplineMeshAttemptedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineAttemptedDraws;
			Telemetry.View.GBuffer.GBufferSplineMeshSuccessfulDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineSuccessfulDraws;
			Telemetry.View.GBuffer.GBufferSplineMeshRejectedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineRejectedDraws;
			Telemetry.View.GBuffer.GBufferSplineMeshSkippedDraws =
				ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineSkippedDraws;
		}
	} // namespace
} // namespace Durin
