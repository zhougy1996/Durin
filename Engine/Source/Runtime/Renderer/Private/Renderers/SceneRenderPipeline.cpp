#include "Renderers/RenderStageTimings.h"
#include "Renderers/SceneRenderingService.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/MeshPassProcessor.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "RenderingThread.h"
#include "CoreGlobals.h"
#include "Resources/RenderTargetLayouts.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin
{
	namespace
	{
		auto ReportSceneRenderGraphRejectedViewState(
			std::string_view Reason,
			FSceneViewStateId Id
		) -> void
		{
			static uint32 DiagnosticCount = 0;
			if (DiagnosticCount >= 16) return;
			++DiagnosticCount;
			DURIN_WARN(
				"Renderer rejected {} view-state identity {}.",
				Reason, FSceneViewStateIdAccess::GetValue(Id)
			);
		}

		auto GetViewportOutput(bool bPresent)
			-> RenderTargetLayouts::EViewportOutput
		{
			return bPresent ? RenderTargetLayouts::EViewportOutput::Present
				: RenderTargetLayouts::EViewportOutput::Offscreen;
		}
	} // namespace

	struct FSceneRenderer::FHistoryCandidates
	{
		std::span<const FViewInfo> InitializedViews;

		~FHistoryCandidates()
		{
			for (const auto& View : InitializedViews)
				if (auto* State = View.Transaction.ViewState) State->GetVolumetricCloudHistory().Abort();
		}
	};

	auto FSceneRenderer::CollectViewForSubmission(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
		FSceneViewStatistics* OutStatistics, std::vector<std::shared_ptr<FPipelineState>>* Requests,
		ERenderViewResult& WarmupResult) -> ERenderViewResult
	{
		const bool bPrepareOnly = PreparationRequests != nullptr;
		RendererPrivate::FRenderStageTimings Timings(bPrepareOnly, "RenderView",
			GRenderFrameCounterRenderThread <= 5 ? 0.0 : 20.0);
		check(IsInRenderingThread());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderView");

		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const bool bObserveViewTelemetry = IsViewRenderTelemetryObserved();
		ViewInfo.Observation.MeshDrawCommandStats = RendererPrivate::FMeshDrawCommandStatsManager({.bDrawStats = OutStatistics || bObserveViewTelemetry, .bGPUVisibility = bObserveViewTelemetry});
		ViewInfo.Logical.Qualification = GetRendererQualificationPolicy();
		Telemetry.View.VolumetricCloud.VolumetricCloudQuality =
			CanonicalizeVolumetricCloudQuality(ViewInfo.Settings.VolumetricCloud.Quality);
		Telemetry.View.VolumetricCloud.VolumetricCloudDebugMode =
			CanonicalizeVolumetricCloudDebugMode(ViewInfo.Settings.VolumetricCloud.DebugMode);

		Timings.Next("PrepareView");
		std::expected<FSceneRenderPlan, ERenderViewResult> Preparation;
		{
			// Material resolution belongs to logical collection, before the resource
			// stages. Preserve its pending result with the same preparation batch.
			FRenderPipelinePreparationBatch Batch(Requests != nullptr);
			Preparation = PrepareView_RenderThread(CommandList, ViewInfo, bPrepareOnly);
			if (Requests) Batch.CollectRequests(*Requests);
			if (Requests && Batch.HasResourcePending())
			{
				WarmupResult = ERenderViewResult::RendererResourcesPending;
				if (bPrepareOnly) return WarmupResult;
			}
		}
		if (!Preparation) return Preparation.error();
		ViewInfo.Logical.PreparedView = std::move(*Preparation);
		const FSceneRenderPlan& PreparedView = *ViewInfo.Logical.PreparedView;
		ViewInfo.Features = BuildSceneFrameFeaturePlan(ViewInfo);
		const auto& Settings = PreparedView.PreparationConfig.Settings;
		if ((ViewInfo.Features.RequiresProductionDeferred() ? !Settings.bHybrid : !Settings.bForward)
			|| ((ViewInfo.Features.RequiresDeferredInputs() || ViewInfo.Features.GBuffer.IsEnabled()) && !Settings.bHybrid))
			return ERenderViewResult::RendererResourcesUnavailable;
		return CollectViewGPUScene(ViewInfo);
	}

	auto FSceneRenderer::ResolveViewForSubmission(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
		std::vector<std::shared_ptr<FPipelineState>>* Requests, ERenderViewResult& WarmupResult) -> ERenderViewResult
	{
		const bool bPrepareOnly = PreparationRequests != nullptr;
		RendererPrivate::FRenderStageTimings Timings(bPrepareOnly, "ResolveView");
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		const auto& Qualification = ViewInfo.Logical.Qualification;
		auto& ViewState = ViewInfo.Transaction.ViewState;
		// A stage can admit a partial draw while its preparation handle still needs a retry.
		const auto ResolveStage = [&](auto Stage) {
			FRenderPipelinePreparationBatch Batch(Requests != nullptr);
			bool bComplete = true;
			auto Result = (this->*Stage)(CommandList, ViewInfo, bComplete);
			const bool bPending = Batch.HasPending();
			if (Result != ERenderViewResult::Success && bPending)
				Result = ERenderViewResult::RendererResourcesPending;
			if (Requests)
			{
				Batch.CollectRequests(*Requests);
				if (WarmupResult == ERenderViewResult::Success)
				{
					if (Batch.HasResourcePending() || (!bComplete && bPending))
						WarmupResult = ERenderViewResult::RendererResourcesPending;
					else if (!bComplete) WarmupResult = ERenderViewResult::RendererResourcesUnavailable;
					else WarmupResult = Result;
				}
				if (bPrepareOnly) return WarmupResult;
			}
			return Result;
		};
		Timings.Next("PrepareViewResources");
		const auto ResourceResult = ResolveStage(&FSceneRenderer::PrepareViewResources_RenderThread);
		if (ResourceResult != ERenderViewResult::Success) return ResourceResult;
		Timings.Next("ResolveSceneResources");
		const auto ResolutionResult = ResolveStage(&FSceneRenderer::ResolveSceneRenderResources_RenderThread);
		if (ResolutionResult != ERenderViewResult::Success) return ResolutionResult;
		Timings.Next("ViewState");
		SelectViewState_RenderThread(ViewInfo);
		// Route preparation only needs the sampling sequence. Do not begin history
		// mutation while resource routes and component admission are being decided.
		if (ViewState) ViewInfo.Transaction.Temporal.SuccessfulSequence = ViewState->GetVolumetricCloudHistory().GetSuccessfulSequence();
		if (Qualification.PendingPrimitive)
		{
			for (uint32 Index = 0; Index < PreparedView.Receiver.StaticMeshes.GetNumSections(); ++Index)
			{
				const auto& Draw = PreparedView.Receiver.StaticMeshes.GetDraw(Index);
				if (const auto* Primitive = PreparedView.Receiver.StaticMeshes.GetPrimitive(Draw);
					Primitive && Primitive->PrimitiveId.Value == *Qualification.PendingPrimitive)
					ViewInfo.Resolved.Scene.Receiver.StaticMeshes.Draws[Draw.ResolvedIndex].bReady = false;
			}
			if (WarmupResult == ERenderViewResult::Success) WarmupResult = ERenderViewResult::RendererResourcesPending;
			if (bPrepareOnly) return WarmupResult;
		}
		if (Qualification.PendingShadowPrimitive && ViewInfo.Resolved.Scene.DirectionalShadow)
		{
			for (uint32 Cascade = 0; Cascade < PreparedView.DirectionalShadow->View.CascadeCount; ++Cascade)
			{
				if (Qualification.PendingShadowCascade && Cascade != *Qualification.PendingShadowCascade) continue;
				const auto& Prepared = PreparedView.DirectionalShadow->StaticMeshes[Cascade];
				auto& Resolved = ViewInfo.Resolved.Scene.DirectionalShadow->StaticMeshes[Cascade];
				for (uint32 Index = 0; Index < Prepared.GetNumSections(); ++Index)
				{
					const auto& Draw = Prepared.GetDraw(Index);
					if (Prepared.GetPrimitive(Draw)->PrimitiveId.Value == *Qualification.PendingShadowPrimitive)
						Resolved.Draws[Draw.ResolvedIndex].bReady = false;
				}
			}
			if (WarmupResult == ERenderViewResult::Success) WarmupResult = ERenderViewResult::RendererResourcesPending;
			if (bPrepareOnly) return WarmupResult;
		}
		Timings.Next("PrepareFeatureResources");
		return ResolveStage(&FSceneRenderer::PrepareFeatureResources_RenderThread);
	}

	auto FSceneRenderer::SetupMeshDrawCommands(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SetupMeshDrawCommands");
		const auto& Qualification = ViewInfo.Logical.Qualification;
		const auto& Options = ViewInfo.Logical.Options;
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		auto& ViewPlan = *ViewInfo.Logical.PreparedView;
		Telemetry.View.StaticMesh.WithheldPrimitives = AdmitStaticMeshDraws(
			ViewPlan.Receiver.StaticMeshes, ViewInfo.Resolved.Scene.Receiver.StaticMeshes);
		if (!RendererPrivate::SetupMeshDrawCommands(CommandList, ViewPlan.Receiver.StaticMeshes,
			ViewInfo.Resolved.Scene.Receiver.StaticMeshes, Options.bEnableDynamicInstancing, &Graph))
			return ERenderViewResult::RendererResourcesUnavailable;
		if (ViewInfo.Resolved.Scene.DirectionalShadow && ViewInfo.Resolved.Scene.DirectionalShadow->bEnabled)
			for (uint32 Cascade = 0; Cascade < ViewPlan.DirectionalShadow->View.CascadeCount; ++Cascade)
			{
				Telemetry.View.DirectionalShadow.ShadowCascades[Cascade].WithheldPrimitives = AdmitStaticMeshDraws(
					ViewPlan.DirectionalShadow->StaticMeshes[Cascade], ViewInfo.Resolved.Scene.DirectionalShadow->StaticMeshes[Cascade]);
				if (!RendererPrivate::SetupMeshDrawCommands(CommandList,
					ViewPlan.DirectionalShadow->StaticMeshes[Cascade], ViewInfo.Resolved.Scene.DirectionalShadow->StaticMeshes[Cascade], Options.bEnableDynamicInstancing, &Graph))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
		if (Qualification.ObserveAdmittedDraws) Qualification.ObserveAdmittedDraws(ViewPlan);
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::FinishSubmission(FViewInfo& ViewInfo, FRDGBuilder& Graph, FSceneViewStatistics* OutStatistics, std::string_view Scope) -> ERenderViewResult
	{
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		// Report the compiled assignment, independently of the async request bit.
		if (Telemetry.View.GBuffer.GPUCullingDispatchedViews != 0)
		{
			const auto Passes = Graph.GetPasses();
			for (uint32 Index = 0; Index < Passes.size(); ++Index)
				if (Passes[Index].Name.starts_with(Scope) && std::string_view(Passes[Index].Name).substr(Scope.size()) == "Scene.GBuffer.GPUCulling")
					for (const auto& Batch : Graph.GetExecutionPlan().Batches)
						if (Index >= Batch.FirstPass && Index - Batch.FirstPass < Batch.NumPasses)
						{
							const auto Queues = GDynamicRHI->RHIGetQueueCapabilities();
							if (Batch.Queue == ERDGQueueAssignment::AsyncCompute && Queues.Compute != Queues.Graphics)
								++Telemetry.View.GBuffer.GPUCullingPhysicalComputeQueueViews;
							else ++Telemetry.View.GBuffer.GPUCullingPhysicalGraphicsQueueViews;
							if (Batch.Queue == ERDGQueueAssignment::AsyncCompute)
								++Telemetry.View.GBuffer.GPUCullingScheduledAsyncQueueViews;
							else ++Telemetry.View.GBuffer.GPUCullingScheduledGraphicsQueueViews;
						}
		}
		const auto Result = Graph.ReadValueAfterExecute(ViewInfo.Completion.value()).Result;
		if (Result == ERenderViewResult::Success)
		{
			FSceneTelemetryPublication(Telemetry, OutStatistics).Commit();
			if (OutStatistics && !Scope.empty())
				for (const auto& Pass : Graph.GetPasses())
					if (Pass.Name.starts_with(Scope)) OutStatistics->Summary.DrawCalls += Pass.RecordedDraws;
		}
		return Result;
	}

	auto FSceneRenderer::InitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FHistoryCandidates& Histories) -> ERenderViewResult
	{
		const FSceneViewRect FullRect{0, 0, Output.GetSizeX(), Output.GetSizeY()};
		// Validate the complete layout before callbacks or temporal history are touched.
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto Rect = View.UnconstrainedViewRect;
			if (Views.size() == 1 && Rect == FSceneViewRect{}) Rect = FullRect;
			if (!Rect.Width || !Rect.Height || uint64(Rect.X) + Rect.Width > FullRect.Width
				|| uint64(Rect.Y) + Rect.Height > FullRect.Height) return ERenderViewResult::InvalidOutput;
			for (const auto& Prior : std::span(Views).first(Index))
			{
				const auto& Other = Prior.UnconstrainedViewRect;
				if ((View.ViewStateId.IsValid() && View.ViewStateId == Prior.ViewStateId)
					|| (Rect.X < Other.X + Other.Width && Other.X < Rect.X + Rect.Width
						&& Rect.Y < Other.Y + Other.Height && Other.Y < Rect.Y + Rect.Height))
					return ERenderViewResult::InvalidOutput;
			}
			View.SetViewRectangle(Rect);
			View.Logical.bFamilyOutput = Views.size() > 1 || Rect != FullRect;
			View.Logical.bFirstFamilyView = View.Logical.bFamilyOutput && Index == 0;
		}

		// Finish collection for every view before freezing a shared scene revision for GPU upload.
		struct FViewPreparation
		{
			FRenderResourcePreparation Handle;
			std::vector<std::shared_ptr<FPipelineState>> Requests;
			bool bTrackDraw = false;
			ERenderViewResult Warmup = ERenderViewResult::Success;
			ERenderViewResult Outcome = ERenderViewResult::Success;
		};
		std::vector<FViewPreparation> Preparations(Views.size());
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Prep = Preparations[Index];
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			if (!PreparationRequests && Family.GetViewPreparation) Prep.Handle = Family.GetViewPreparation(Index, View);
			Prep.bTrackDraw = Prep.Handle.NeedsPreparation();
			// A cut belongs to the view stream even when this draw exits before collection.
			if (!PreparationRequests && View.bDiscardHistory)
				if (auto* State = Service.ViewStates.Find(View.ViewStateId))
					State->HZBOcclusionTester.Invalidate();
			Prep.Outcome = CollectViewForSubmission(Commands, View, Statistics,
				Prep.bTrackDraw ? &Prep.Requests : PreparationRequests, Prep.Warmup);
			if (Prep.Outcome != ERenderViewResult::Success) break;
		}
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Prep = Preparations[Index];
			if (Prep.Outcome == ERenderViewResult::Success && View.Resolved.GPUSceneDynamicContext
				&& !View.Resolved.GPUSceneDynamicContext->Upload(Graph))
				Prep.Outcome = ERenderViewResult::RendererResourcesUnavailable;
			if (Prep.Outcome == ERenderViewResult::Success)
				Prep.Outcome = ResolveViewForSubmission(Commands, View, Prep.bTrackDraw ? &Prep.Requests : PreparationRequests, Prep.Warmup);
			if (Prep.bTrackDraw)
				Service.CompleteViewPreparation(View.Logical.Scene, Prep.Handle,
					Prep.Warmup == ERenderViewResult::Success ? Prep.Outcome : Prep.Warmup, std::move(Prep.Requests));
			if (Prep.Outcome != ERenderViewResult::Success) return Prep.Outcome;
			if (PreparationRequests) continue;
			const auto DrawSetup = SetupMeshDrawCommands(Graph, Commands, View);
			if (DrawSetup != ERenderViewResult::Success) return DrawSetup;
			Histories.InitializedViews = std::span(Views).first(Index + 1);
			BeginTemporalState_RenderThread(View);
		}

		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult
	{
		FPreparedShaderMapScope ShaderScope(true);
		FSceneViewFamilyResult Result;
		if (Family.StatisticsScope == EViewStatisticsScope::AllViews) Result.PerViewStatistics.resize(Views.size());
		else if (Family.StatisticsScope == EViewStatisticsScope::PrimaryView) Result.PerViewStatistics.resize(1);
		const uint64 DrawsBefore = Commands.GetNumRecordedDrawCommands();
		FHistoryCandidates Histories;
		FRDGBuilder Graph;
		const auto Initialized = InitViews(Graph, Commands, Result, Histories);
		if (PreparationRequests) return {.Result = Initialized};
		Result.Result = Initialized;
		if (Initialized == ERenderViewResult::Success)
		{
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
			if (Render(Graph, Commands))
			{
				auto Capture = Family.bCaptureGraph ? std::make_shared<FRDGCapture>() : nullptr;
				if (ExecuteGraph_RenderThread(Graph, Commands, Capture.get())) Result.Result = ERenderViewResult::Success;
				Result.GraphCapture = std::move(Capture);
			}
		}
		// Release pending transactions even when view setup or graph authoring stopped early.
		for (const auto& View : Views)
			if (View.Resolved.GPUSceneDynamicContext && !View.Resolved.GPUSceneDynamicContext->RegisterGraphUse(Graph)
				&& Result.Result == ERenderViewResult::Success)
				Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		if (Result.Result != ERenderViewResult::Success)
		{
			Result.PerViewStatistics.clear();
			return Result;
		}
		FinishViews(Graph, Result, Commands.GetNumRecordedDrawCommands() - DrawsBefore);
		return Result;
	}

	auto FSceneRenderer::FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result, uint64 RecordedDraws) -> void
	{
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			const auto Scope = Views[Index].Logical.bFamilyOutput ? std::format("View[{}]/", Index) : std::string{};
			const auto Outcome = FinishSubmission(Views[Index], Graph,
				Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr, Scope);
			if (Outcome != ERenderViewResult::Success)
			{
				Result.Result = Outcome;
				Result.PerViewStatistics.clear();
				return;
			}
		}
		if (!Result.PerViewStatistics.empty() && Views.size() == 1)
			Result.PerViewStatistics.front().Summary.DrawCalls = RecordedDraws;
		Result.Result = ERenderViewResult::Success;
	}

	auto FSceneRenderer::PrepareViewResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, bool&) -> ERenderViewResult
	{
		auto* Scene = ViewInfo.Logical.Scene;
		const auto& Options = ViewInfo.Logical.Options;
		auto& SkydomeMeshPass = Service.SkydomeMeshPass;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.EnsureViewResources");
			// Generate before Scene Color. World-driven scenes already admitted work
			// at frame start; extra views must not move their refresh deadline.
			// Failure is non-fatal: StaticMeshRenderer binds the complete black
			// environment fallback set instead.
			if (Scene && Scene->SkyLighting->WorldUpdateFrame!=GRenderFrameCounterRenderThread)
			{
				FRenderPipelinePreparationBatch OptionalBatch(false);
				Service.UpdateSkyLighting_RenderThread(CommandList, *Scene);
			}
			// Sky resources include a static index upload, so initialize them before
			// entering the Scene Color render pass.
			auto& Environment = ViewInfo.Logical.PreparedView->Environment;
			const bool bSkyBoxResourcesReady = !Environment || (SkydomeMeshPass.EnsureResources_RenderThread()
				&& SkydomeMeshPass.PrepareMaterial_RenderThread(CommandList, ViewInfo, Scene, *Environment, ViewInfo.Features.RequiresProductionDeferred()));
			if (!bSkyBoxResourcesReady)
			{
				return ERenderViewResult::RendererResourcesUnavailable;
			}
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::SelectViewState_RenderThread(FViewInfo& ViewInfo) -> void
	{
		const auto Width = ViewInfo.Logical.Width;
		const auto Height = ViewInfo.Logical.Height;
		auto*& ViewState = ViewInfo.Transaction.ViewState;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		ViewState = Service.ViewStates.Find(ViewInfo.ViewStateId);
		if (ViewState != nullptr && ViewState->GetVolumetricCloudHistory().IsSubmissionActive())
		{
			TemporalContext.OutputWidth = Width;
			TemporalContext.OutputHeight = Height;
			TemporalContext.RenderFrame =
				GRenderFrameCounterRenderThread;
			TemporalContext.Discontinuities =
				ESceneViewDiscontinuity::DuplicateSubmission;
			ReportSceneRenderGraphRejectedViewState(
				"an interleaved submission for",
				ViewInfo.ViewStateId
			);
			ViewState = nullptr;
		}
	}

	auto FSceneRenderer::BeginTemporalState_RenderThread(FViewInfo& ViewInfo) -> void
	{
		auto* Scene = ViewInfo.Logical.Scene;
		const auto Width = ViewInfo.Logical.Width;
		const auto Height = ViewInfo.Logical.Height;
		auto*& ViewState = ViewInfo.Transaction.ViewState;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		if (ViewState != nullptr)
		{
			TemporalContext = ViewState->GetVolumetricCloudHistory().Begin(
				BuildSceneViewTemporalMetadata(
					ViewInfo, Scene, Width, Height
				),
				GRenderFrameCounterRenderThread, ViewInfo.bDiscardHistory
			);
		}
		else if (TemporalContext.Discontinuities
				 != ESceneViewDiscontinuity::DuplicateSubmission)
		{
			TemporalContext.OutputWidth = Width;
			TemporalContext.OutputHeight = Height;
			TemporalContext.RenderFrame =
				GRenderFrameCounterRenderThread;
			TemporalContext.Discontinuities =
				ESceneViewDiscontinuity::MissingState;
			if (ViewInfo.ViewStateId.IsValid())
			{
				ReportSceneRenderGraphRejectedViewState(
					"a missing, released, or foreign",
					ViewInfo.ViewStateId
				);
			}
		}
	}

	auto FSceneRenderer::PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, bool& bComplete) -> ERenderViewResult
	{
		const bool bPrepareOnly = PreparationRequests != nullptr;
		const bool bPrecache = FRenderPipelinePreparationBatch::ShouldPrecachePipelines();
		auto* OutputTarget = ViewInfo.Logical.OutputTarget;
		const auto Width = ViewInfo.Logical.Width;
		const auto Height = ViewInfo.Logical.Height;
		const auto& Qualification = ViewInfo.Logical.Qualification;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		auto& FeaturePlan = ViewInfo.Features;
		auto& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		const bool bPresentOutput = ViewInfo.Logical.bPresentOutput;
		auto& StaticMeshRenderer = Service.StaticMeshRenderer;
		auto& ContactShadowRenderer = Service.ContactShadowRenderer;
		auto& VolumetricCloudRenderer = Service.VolumetricCloudRenderer;
		auto& VolumetricCloudShadowRenderer = Service.VolumetricCloudShadowRenderer;
		auto& EditorAssistanceRenderer = Service.EditorAssistanceRenderer;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareFeatureResources");
			const RenderTargetLayouts::EViewportOutput ViewportOutput =
				GetViewportOutput(bPresentOutput);
			const RendererEditorAssistance::FRequest EditorAssistanceRequest =
				FEditorAssistanceRenderer::AnalyzeRequest(ViewInfo, ViewportOutput, {},
					OutputTarget->GetFormat());
			RendererEditorAssistance::FPrepared& PreparedEditorAssistance =
				ViewInfo.Logical.EditorAssistance;
			if (!EditorAssistanceRequest.IsEmpty())
				PreparedEditorAssistance = EditorAssistanceRenderer.Prepare_RenderThread(
					CommandList, ViewInfo, EditorAssistanceRequest);
			const bool bHasEditorAssistance =
				PreparedEditorAssistance.HasDrawableOperation();
			auto Targets = bHasEditorAssistance
				? RenderTargetLayouts::MakeScenePostProcessOutput(OutputTarget->GetFormat())
				: RenderTargetLayouts::MakeFinalScenePostProcessOutput(ViewportOutput, OutputTarget->GetFormat());
			if (ViewInfo.Logical.bFamilyOutput)
				Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(OutputTarget->GetFormat(),
					ERHIAccess::ColorAttachmentReadWrite, ViewInfo.Logical.bFirstFamilyView
						? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load);
			if (!Service.PostProcessRenderer.Prepare_RenderThread(CommandList,
				ViewInfo.Settings.PostProcess.bEnableFXAA, Targets, ResolvedSceneResources.PostProcess))
				return ERenderViewResult::RendererResourcesUnavailable;
			ResolvedSceneResources.PostProcess.bClearFamilyOutput = ViewInfo.Logical.bFirstFamilyView;
			Service.PostProcessRenderer.PrepareBloom_RenderThread(
				ViewInfo, ViewInfo.Logical.Options, ResolvedSceneResources.PostProcess);
			ResolvedSceneResources.PostProcessMaterial = Service.PostProcessRenderer.PrepareMaterial_RenderThread(
				CommandList, ViewInfo, ViewInfo.Logical.Options, ViewInfo.Logical.Scene, Width, Height,
				Qualification.bFailPostProcessMaterialPreparation, Qualification.bFailPostProcessMaterialBindings);
			if (bHasEditorAssistance)
				FeaturePlan.EditorAssistance.Purposes =
					ESceneFeaturePurpose::Production;
			const bool bWantsProductionDeferred =
				FeaturePlan.RequiresProductionDeferred();
			if (bWantsProductionDeferred
				&& !StaticMeshRenderer.PrepareHybridRetainedResources_RenderThread(
						PreparedView.Receiver.StaticMeshes,
						ResolvedSceneResources.Receiver.StaticMeshes
					))
				bComplete = false;
			if (bWantsProductionDeferred)
			{
				const auto& Meshes = PreparedView.Receiver.StaticMeshes;
				const auto IsReadyWater = [&](const FPreparedStaticMeshDraw& Draw) {
					return ResolvedSceneResources.Receiver.StaticMeshes.IsReady(Draw)
						&& Draw.Command->Material.PlanningPassIdentity.ShaderMap.ShadingModel == EMaterialShadingModel::SingleLayerWater;
				};
				if (std::ranges::any_of(Meshes.Opaque, IsReadyWater) || std::ranges::any_of(Meshes.Masked, IsReadyWater))
				{
					if (!Service.PostProcessRenderer.PrepareWaterSnapshot_RenderThread(CommandList,
						ResolvedSceneResources.WaterSnapshot.emplace()))
						return ERenderViewResult::RendererResourcesUnavailable;
					if (ResolvedSceneResources.Receiver.StaticMeshes.Environment && !Qualification.bDisableWaterReflections
						&& Qualification.WaterVolumeReadback == EWaterVolumeReadback::None
						&& !Service.PostProcessRenderer.PrepareWaterReflection_RenderThread(ResolvedSceneResources.WaterReflection.emplace()))
						return ERenderViewResult::RendererResourcesUnavailable;
				}
			}
			const bool bNeedsGBuffer = FeaturePlan.GBuffer.IsEnabled();
			auto& PreparedContactRoute = FeaturePlan.ContactVisibility.Decision;
			const bool bForceContactShadowVisibilityFragment =
				Qualification.bForceFragmentContactVisibility
				|| ViewInfo.Settings.DirectionalShadow.ContactRoutePreference
					== EContactShadowRoutePreference::Fragment;
			const bool bForceContactShadowVisibilityCompute =
				!Qualification.bForceFragmentContactVisibility
				&& ViewInfo.Settings.DirectionalShadow.ContactRoutePreference
					== EContactShadowRoutePreference::Compute;
			if (FeaturePlan.ContactVisibility.IsEnabled()
				&& PreparedView.DirectionalShadow)
			{
				PreparedContactRoute = ContactShadowRenderer.PrepareRoute_RenderThread(
					CommandList, true, bNeedsGBuffer,
					!bForceContactShadowVisibilityCompute,
					!bForceContactShadowVisibilityFragment, ViewInfo,
					PreparedView.DirectionalShadow->View.LightDirection, Width, Height);
			}
			const bool bForceCloudFragment =
				Qualification.bForceFragmentVolumetricCloud;
			if (FeaturePlan.CloudShadow.IsEnabled()
				&& PreparedView.VolumetricCloud && ResolvedSceneResources.VolumetricCloud)
			{
				const auto Prepared =
					VolumetricCloudShadowRenderer.PrepareRoute_RenderThread(CommandList,
					{.bRequested = true,
						.BaseDensity = PreparedView.VolumetricCloud->Textures.BaseDensity,
						.DetailDensity = PreparedView.VolumetricCloud->Textures.DetailDensity,
						.Weather = ResolvedSceneResources.VolumetricCloud->Weather,
						.DensitySampler =
							ResolvedSceneResources.VolumetricCloud->DensitySampler,
						.Parameters = PreparedView.VolumetricCloud->Parameters,
						.View = &ViewInfo,
						.QualityTier = CanonicalizeVolumetricCloudQuality(
							ViewInfo.Settings.VolumetricCloud.Quality),
						.Width = Width, .Height = Height},
					true, !bForceCloudFragment);
				FeaturePlan.CloudShadow.Decision = Prepared;
			}
			if (FeaturePlan.CloudSpatial.IsEnabled()
				&& PreparedView.VolumetricCloud && ResolvedSceneResources.VolumetricCloud)
			{
				const FVolumetricCloudRenderer::FTextureBindings Textures{
					.BaseDensity = PreparedView.VolumetricCloud->Textures.BaseDensity,
					.DetailDensity = PreparedView.VolumetricCloud->Textures.DetailDensity,
					.Weather = ResolvedSceneResources.VolumetricCloud->Weather,
					.DensitySampler = ResolvedSceneResources.VolumetricCloud->DensitySampler};
				const auto Prepared = VolumetricCloudRenderer.PrepareRoute_RenderThread(
					CommandList,
					{.bRequested = true,
						.Textures = Textures,
						.Parameters = PreparedView.VolumetricCloud->Parameters,
						.View = &ViewInfo,
						.QualityTier = CanonicalizeVolumetricCloudQuality(
							ViewInfo.Settings.VolumetricCloud.Quality),
						.SuccessfulSequence = TemporalContext.SuccessfulSequence,
						.Width = static_cast<uint32>(std::max(
							FeaturePlan.CloudSpatial.Extent.x, 0)),
						.Height = static_cast<uint32>(std::max(
							FeaturePlan.CloudSpatial.Extent.y, 0)),
						.OutputWidth = Width,
						.OutputHeight = Height},
					true, !bForceCloudFragment);
				FeaturePlan.CloudSpatial.Decision = Prepared;
			}
			auto IsPreparationPending = [&](EScenePreparationPending Feature) {
				if (Qualification.PendingFeature != Feature) return false;
				FRenderPipelinePreparationBatch::MarkResourcePending();
				return true;
			};
			bool FixedPipelinesReady = true;
			const FRHICapabilities* Capabilities = GDynamicRHI
				? GDynamicRHI->RHIGetCapabilities() : nullptr;
			if (FeaturePlan.GBuffer.IsEnabled()
				&& FStaticMeshRenderer::NeedsGBufferModelData(PreparedView.Receiver.StaticMeshes)
				&& (!Capabilities || Capabilities->MaxColorAttachments < 5))
				return ERenderViewResult::RendererResourcesUnavailable;
			FeaturePlan.GBuffer.InstanceCullingMode = EInstanceCullingMode::Disabled;
			if (FeaturePlan.GBuffer.IsEnabled() && ViewInfo.Logical.Options.bEnableGPUCulling)
			{
				FeaturePlan.GBuffer.InstanceCullingMode = !Capabilities || !Capabilities->bSupportsIndirectDraw
					? EInstanceCullingMode::Unsupported
					: Service.InstanceCullingManager.EnsureResources_RenderThread(Qualification.GPUCullingFailure, bPrecache)
						? EInstanceCullingMode::Enabled : EInstanceCullingMode::ResourcesUnavailable;
			}
			if (FeaturePlan.GBuffer.IsEnabled())
				bComplete &= StaticMeshRenderer.PrepareGBufferPipelines_RenderThread(
					Service.GBufferRenderer, PreparedView.Receiver.StaticMeshes,
					ResolvedSceneResources.Receiver.StaticMeshes);
			std::vector<RendererPrivate::FStaticMeshCommandBuildRequest> CacheRequests;
			RendererPrivate::FMeshDrawCommandBindingCache BindingCache;
			if (FixedPipelinesReady)
				FixedPipelinesReady = StaticMeshRenderer.PrepareUniforms_RenderThread(CommandList,
					ViewInfo.Logical.Scene, ViewInfo,
					PreparedView.Receiver.StaticMeshes, ResolvedSceneResources.Receiver.StaticMeshes,
					CacheRequests, bWantsProductionDeferred, bNeedsGBuffer, false, !bPrepareOnly);
			if (FixedPipelinesReady && !CacheRequests.empty())
				FPrimitiveSceneInfo::BuildCachedMeshDrawCommands(*ViewInfo.Logical.Scene, CacheRequests, BindingCache);
			if (FixedPipelinesReady)
			{
				const auto& Prepared = PreparedView.Receiver.StaticMeshes;
				auto& Resolved = ResolvedSceneResources.Receiver.StaticMeshes;
				bComplete &= bPrepareOnly
					? StaticMeshRenderer.CheckDrawResources_RenderThread(CommandList, BindingCache, Prepared, Resolved)
					: StaticMeshRenderer.BindDrawPasses_RenderThread(CommandList, BindingCache, Prepared, Resolved,
						ResolvedSceneResources.Lighting.UniformBuffer, ResolvedSceneResources.Lighting.GetLocalRange());
			}
			if (bPrecache && !std::ranges::all_of(ResolvedSceneResources.Receiver.StaticMeshes.Draws, &FResolvedMeshDrawRecord::bReady))
				bComplete = false;
			if (FeaturePlan.Deferred.IsEnabled())
			{
				bool bAllVariantsReady = true;
				FixedPipelinesReady &= Service.DeferredDirectionalLightingRenderer.EnsureResources_RenderThread(CommandList,
					bWantsProductionDeferred, FeaturePlan.RequiresIsolatedDeferred(), bPrecache ? &bAllVariantsReady : nullptr);
				bComplete &= bAllVariantsReady;
			}
			if (FeaturePlan.AmbientOcclusion.IsEnabled())
			{
				bool bAllVariantsReady = true;
				if (IsPreparationPending(EScenePreparationPending::AmbientOcclusion)
					|| !Service.GroundTruthAmbientOcclusionRenderer.EnsureResources_RenderThread(CommandList,
						FeaturePlan.AmbientOcclusion.Quality, bPrecache ? &bAllVariantsReady : nullptr))
				{
					bComplete = false;
					FeaturePlan.AmbientOcclusion.Purposes = ESceneFeaturePurpose::None;
				}
				bComplete &= bAllVariantsReady;
			}
			if (FeaturePlan.GBufferDebug.IsEnabled()
				&& !Service.GBufferDebugRenderer.EnsureResources_RenderThread(CommandList, bPrecache))
			{
				bComplete = false;
				FeaturePlan.GBufferDebug.Purposes = ESceneFeaturePurpose::None;
			}
			if (FeaturePlan.CloudSpatial.IsEnabled() && PreparedView.VolumetricCloud)
			{
				if (IsPreparationPending(EScenePreparationPending::CloudComposite)
					|| !VolumetricCloudRenderer.EnsureCompositeResources_RenderThread(CommandList))
				{
					bComplete = false;
					FeaturePlan.CloudSpatial.Purposes = ESceneFeaturePurpose::None;
					FeaturePlan.CloudSpatial.Decision.Route = FVolumetricCloudRenderer::ERoute::Disabled;
				}
				if (!FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(ViewInfo.Settings.VolumetricCloud.Quality).IsFullResolution())
				{
					const bool bTemporalReady = !IsPreparationPending(EScenePreparationPending::CloudTemporal)
						&& VolumetricCloudRenderer.EnsureTemporalResources_RenderThread(CommandList);
					FeaturePlan.CloudSpatial.bTemporalReady = bTemporalReady;
					bComplete &= bTemporalReady;
				}
			}
			if (!FixedPipelinesReady)
				return ERenderViewResult::RendererResourcesUnavailable;
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::ExecuteGraph_RenderThread(
		FRDGBuilder& Graph,
		FRHICommandListImmediate& CommandList,
		FRDGCapture* OutRenderGraphCapture
	) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ExecuteGraph");
		FGPUTimingQueryRHIRef Timing;
		if (Service.ViewGPUTimingSink && ShouldSampleRHIGPUTiming()) Timing = GDynamicRHI->RHICreateGPUTimingQuery();
		if (Timing) CommandList.BeginGPUTimingQuery(Timing);
		const auto Result = Graph.Execute(CommandList, &Service.RDGAllocator);
		if (Timing)
		{
			CommandList.EndGPUTimingQuery(Timing);
			Service.ViewGPUTimingSink(std::move(Timing));
		}
		// A whole-view GPU timing query prevents dispatch inside the graph.
		// Hand its closed prefix to RHI before later view/UI work is recorded.
		if (CommandList.IsRHIThreadEnabled() && CommandList.CanDispatchToRHIThread())
			CommandList.DispatchToRHIThread();
		const bool Executed = Result.has_value();
		if (!Executed)
		{
			DURIN_WARN("Scene render graph {} failed: {}",
				Durin::GetRDGExecutionStatus(Result) == ERDGExecutionStatus::CompileFailed ? "compilation" : "execution",
				ToString(Result.error()));
		}
		PublishSceneRenderGraphCapture(
			Graph, OutRenderGraphCapture);
		return Executed;
	}
} // namespace Durin
