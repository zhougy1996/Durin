#include "Renderers/RenderStageTimings.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/SceneRenderingService.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/MeshPassProcessor.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RHIDrawCounter.h"
#include "RDG/RDG.h"
#include "RenderingThread.h"
#include "CoreGlobals.h"
#include "Misc/Time.h"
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
		FSceneViewStatistics* OutStatistics, FViewResourcePreparation& Demand, bool bPrepareOnly) -> ERenderViewResult
	{
		RendererPrivate::FRenderStageTimings Timings(bPrepareOnly, "RenderView",
			GRenderFrameCounterRenderThread <= 5 ? 0.0 : 20.0);
		check(IsInRenderingThread());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderView");

		// A collection callback may change qualification policy for the next view.
		ViewInfo.Logical.Qualification = GetRendererQualificationPolicy();
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const bool bObserveViewTelemetry = IsViewRenderTelemetryObserved();
		const bool bCapturePrimary = Family.bCaptureGraph && !bPrepareOnly && &ViewInfo == &Views.front();
		ViewInfo.Observation.MeshDrawCommandStats = RendererPrivate::FMeshDrawCommandStatsManager({
			.bDrawStats = OutStatistics || bObserveViewTelemetry || bCapturePrimary,
			.bGPUVisibility = bCapturePrimary});
		Telemetry.View.VolumetricCloud.VolumetricCloudQuality =
			CanonicalizeVolumetricCloudQuality(ViewInfo.Settings.VolumetricCloud.Quality);
		Telemetry.View.VolumetricCloud.VolumetricCloudDebugMode =
			CanonicalizeVolumetricCloudDebugMode(ViewInfo.Settings.VolumetricCloud.DebugMode);

		Timings.Next("PrepareView");
		std::expected<FSceneRenderPlan, ERenderViewResult> Preparation;
		{
			// Material resolution belongs to logical collection, before the resource
			// stages. Preserve its pending result with the same preparation batch.
			FViewResourcePreparation::FBatch Batch(Demand);
			auto* DrawViewState = bPrepareOnly ? nullptr : Service.ViewStates.Find(ViewInfo.ViewStateId);
			Preparation = PrepareView_RenderThread(CommandList, ViewInfo, DrawViewState);
		}
		if (!Preparation) return Preparation.error();
		ViewInfo.Logical.PreparedView = std::move(*Preparation);
		const FSceneRenderPlan& PreparedView = *ViewInfo.Logical.PreparedView;
		ViewInfo.PipelineState = BuildPerViewPipelineState(ViewInfo);
		const auto& Settings = PreparedView.PreparationConfig.Settings;
		if ((!FamilyPipelineState.UsesDeferredSceneColor() && !Settings.bForward)
			|| (ViewInfo.PipelineState.bNeedsGBuffer && !Settings.bHybrid))
			return ERenderViewResult::RendererResourcesUnavailable;
		if (PreparedView.DirectionalShadow)
		{
			ViewInfo.Resolved.Scene.DirectionalShadow.emplace();
			for (uint32 Cascade = 0; Cascade < PreparedView.DirectionalShadow->View.CascadeCount; ++Cascade)
				FinishShadowCascade(ViewInfo, Cascade);
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::ResolveViewForSubmission(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
		FViewResourcePreparation& Demand, FInstanceCullingResources& CullingResources, bool bPrepareOnly) -> ERenderViewResult
	{
		RendererPrivate::FRenderStageTimings Timings(bPrepareOnly, "ResolveView");
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		const auto& Qualification = ViewInfo.Logical.Qualification;
		auto& ViewState = ViewInfo.Transaction.ViewState;
		Timings.Next("PrepareSkydome");
		if (auto& Environment = ViewInfo.Logical.PreparedView->Environment)
		{
			FViewResourcePreparation::FBatch SkyBatch(Demand);
			auto& Skydome = Service.SkydomeMeshPass;
			if (!Skydome.EnsureResources_RenderThread() || !Skydome.PrepareMaterial_RenderThread(
				CommandList, ViewInfo, Scene, *Environment, FamilyPipelineState.UsesDeferredSceneColor()))
				return SkyBatch.HasResourcePending() ? ERenderViewResult::RendererResourcesPending : ERenderViewResult::RendererResourcesUnavailable;
		}
		Timings.Next("ResolveSceneResources");
		const auto ResolutionResult = ResolveSceneRenderResources_RenderThread(CommandList, ViewInfo, Demand, bPrepareOnly);
		if (ResolutionResult != ERenderViewResult::Success) return ResolutionResult;
		Timings.Next("ViewState");
		SelectViewState_RenderThread(ViewInfo);
		// Route preparation only needs the sampling sequence. Do not begin history
		// mutation while resource routes and component admission are being decided.
		if (ViewState) ViewInfo.Transaction.Temporal.SuccessfulSequence = ViewState->GetVolumetricCloudHistory().GetSuccessfulSequence();
		if (const auto& Pending = Qualification.Faults.PendingMesh)
		{
			const auto Withhold = [&](const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved) {
				for (uint32 Index = 0; Index < Prepared.GetNumSections(); ++Index)
				{
					const auto& Draw = Prepared.GetDraw(Index);
					if (const auto* Primitive = Prepared.GetPrimitive(Draw); Primitive && Primitive->PrimitiveId.Value == Pending->Primitive)
						Resolved.Draws[Draw.ResolvedIndex].bReady = false;
				}
				Demand.Retry();
			};
			auto& SceneResources = ViewInfo.Resolved.Scene;
			if (!Pending->ShadowCascade)
				Withhold(PreparedView.Receiver.StaticMeshes, SceneResources.Receiver.StaticMeshes);
			else if (SceneResources.DirectionalShadow && *Pending->ShadowCascade < PreparedView.DirectionalShadow->View.CascadeCount)
			{
				const auto Cascade = *Pending->ShadowCascade;
				Withhold(PreparedView.DirectionalShadow->StaticMeshes[Cascade], SceneResources.DirectionalShadow->StaticMeshes[Cascade]);
			}
		}
		Timings.Next("PrepareFeatureResources");
		return PrepareFeatureResources_RenderThread(CommandList, ViewInfo, Demand, CullingResources, bPrepareOnly);
	}

	auto FSceneRenderer::SetupMeshDrawCommands(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SetupMeshDrawCommands");
		const auto& Qualification = ViewInfo.Logical.Qualification;
		const auto& Options = Family.Options;
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		auto& ViewPlan = *ViewInfo.Logical.PreparedView;
		Telemetry.View.StaticMesh.WithheldPrimitives = AdmitStaticMeshDraws(
			ViewPlan.Receiver.StaticMeshes, ViewInfo.Resolved.Scene.Receiver.StaticMeshes);
		if (!RendererPrivate::SetupMeshDrawCommands(CommandList, ViewPlan.Receiver.StaticMeshes,
			ViewInfo.Resolved.Scene.Receiver.StaticMeshes, Options.bEnableDynamicInstancing, &Graph, &Qualification.Faults.RejectDraw))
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
		if (Qualification.ObserveAdmittedDraws)
			Qualification.ObserveAdmittedDraws(ViewPlan);
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::FinishSubmission(FViewInfo& ViewInfo, FRDGBuilder& Graph, FSceneViewStatistics* OutStatistics) -> void
	{
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		if (const auto& Shadow = ViewInfo.Resolved.Scene.DirectionalShadow; Shadow && Shadow->bEnabled)
		{
			const auto Count = ViewInfo.Logical.PreparedView->DirectionalShadow->View.CascadeCount;
			FDirectionalShadowRenderer::Complete_RenderThread(std::span(Shadow->StaticMeshes).first(Count), Telemetry.View);
		}
		auto& GBuffer = Telemetry.View.GBuffer;
		if (GBuffer.GPUCullingDispatchedViews != 0)
		{
			if (const auto Queues = Graph.GetPassQueueInfo(GBuffer.GPUCullingPass))
			{
				if (Queues->bUsesIndependentCompute) ++GBuffer.GPUCullingPhysicalComputeQueueViews;
				else ++GBuffer.GPUCullingPhysicalGraphicsQueueViews;
				if (Queues->Scheduled == ERDGQueueAssignment::AsyncCompute) ++GBuffer.GPUCullingScheduledAsyncQueueViews;
				else ++GBuffer.GPUCullingScheduledGraphicsQueueViews;
			}
		}
		FSceneTelemetryPublication(Telemetry, OutStatistics).Commit(
			*ViewInfo.Logical.PreparedView, ViewInfo.Resolved.Scene, SortedLights, ViewInfo.ViewLightingChannelMask);
		if (OutStatistics && ViewInfo.Observation.DrawCounter)
			OutStatistics->Summary.DrawCalls = ViewInfo.Observation.DrawCounter->GetDrawCount();
	}

	void FSceneRenderer::PrepareFamilyLights()
	{
		for (auto& View : Views)
			View.Logical.Requirements = BuildSceneViewRequirements(View, Family.Options);
		if (!Scene) return;
		const auto GatherSample = RendererSamples::LocalLightGather.Get();
		const auto Start = GatherSample ? FTime::Nanoseconds() : 0;
		GatherAndSortLights(SortedLights);
		for (auto& View : Views)
			View.Logical.MainDirectionalLight = SortedLights.FindMainDirectionalLight(View.ViewLightingChannelMask);
		if (GatherSample) GatherSample(FTime::Nanoseconds() - Start);
	}

	auto FSceneRenderer::InitFamilyLayout() -> ERenderViewResult
	{
		if (!FamilyPipelineState.SceneColorRoute) return ERenderViewResult::InvalidOutput;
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
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::PrepareFamilyResources(FRHICommandListImmediate& Commands, FViewResourcePreparation& Demand) -> ERenderViewResult
	{
		FPreparedShaderMapScope ShaderScope(true);
		auto Collected = InitFamilyLayout();
		if (Collected != ERenderViewResult::Success) return Collected;

		PrepareFamilyLights();
		size_t Count = 0;
		for (auto& View : Views)
		{
			Collected = CollectViewForSubmission(Commands, View, nullptr, Demand, true);
			if (Collected != ERenderViewResult::Success) break;
			++Count;
		}
		FInstanceCullingResources CullingResources;
		for (auto& View : std::span(Views).first(Count))
		{
			const auto Resolved = ResolveViewForSubmission(Commands, View, Demand, CullingResources, true);
			if (Resolved != ERenderViewResult::Success) return Resolved;
		}
		return Collected;
	}

	auto FSceneRenderer::InitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FHistoryCandidates& Histories, FInstanceCullingResources& CullingResources, FInstanceCullingManager& InstanceCullingManager) -> ERenderViewResult
	{
		const auto Layout = InitFamilyLayout();
		if (Layout != ERenderViewResult::Success) return Layout;
		// Finish collection for every view before freezing a shared scene revision for GPU upload.
		struct FViewSubmission
		{
			std::vector<std::shared_ptr<FPipelineState>> Requests;
			FViewResourcePreparation DrawDemand;
			ERenderViewResult CollectionResult = ERenderViewResult::Success;

		};
		std::vector<FViewPreparationRequest> Handles;
		if (Family.GetViewPreparations)
		{
			Handles.reserve(Views.size());
			for (const auto& View : Views) Handles.push_back({View, {}});
			Family.GetViewPreparations(Handles);
		}
		PrepareFamilyLights();
		std::vector<FViewSubmission> Preparations(Views.size());
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Prep = Preparations[Index];
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			if (!Handles.empty() && Handles[Index].Handle.NeedsPreparation()) Prep.DrawDemand.Requests = &Prep.Requests;
			Prep.CollectionResult = CollectViewForSubmission(Commands, View, Statistics, Prep.DrawDemand, false);
			if (Prep.CollectionResult == ERenderViewResult::Success)
				Prep.CollectionResult = CollectViewGPUScene(View);
			if (Prep.CollectionResult != ERenderViewResult::Success) break;
		}
		// World ticks already service their scene at frame start. Direct draws service
		// it once for the family before any view resolves its environment binding.
		if (Preparations.front().CollectionResult == ERenderViewResult::Success
			&& Scene && Scene->SkyLighting->WorldUpdateFrame != GRenderFrameCounterRenderThread)
		{
			FRenderPipelinePreparationBatch OptionalBatch(false);
			Service.UpdateSkyLighting_RenderThread(Commands, *Scene);
		}
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Prep = Preparations[Index];
			auto Outcome = Prep.CollectionResult;
			if (Outcome == ERenderViewResult::Success)
			{
				const auto& Dynamic = View.Resolved.GPUSceneDynamicContext;
				Outcome = Dynamic && !Dynamic->Upload(Graph) ? ERenderViewResult::RendererResourcesUnavailable
					: ResolveViewForSubmission(Commands, View, Prep.DrawDemand, CullingResources, false);
			}
			// A draw publishes its per-view handle before draw-only setup can fail.
			if (Prep.DrawDemand.Requests)
			{
				Prep.DrawDemand.ObserveDraw(Outcome);
				Service.CompleteViewPreparation(Scene, Handles[Index].Handle, Prep.DrawDemand.Descriptions, std::move(Prep.Requests));
			}
			if (Outcome != ERenderViewResult::Success) return Outcome;
			const auto DrawSetup = SetupMeshDrawCommands(Graph, Commands, View);
			if (DrawSetup != ERenderViewResult::Success) return DrawSetup;
			auto& ResolvedScene = View.Resolved.Scene;
			if (ResolvedScene.GBufferInstanceCullingMode == EInstanceCullingMode::Enabled)
			{
				ResolvedScene.InstanceCullingViewId = InstanceCullingManager.RegisterView(
					View, View.Logical.PreparedView->Receiver.CullingFrustum);
			}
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
		const bool bCountInvocation = Views.size() == 1 && !Result.PerViewStatistics.empty();
		const uint64 DrawsBefore = bCountInvocation ? Commands.GetNumRecordedDrawCommands() : 0;
		FHistoryCandidates Histories;
		FRDGBuilder Graph;
		if (Family.bCaptureGraph) Graph.BeginCapture();
		if (Views.size() > 1)
			for (size_t Index = 0; Index < Result.PerViewStatistics.size(); ++Index)
				Views[Index].Observation.DrawCounter = Graph.AllocObject<FRHIDrawCounter>();
		auto& CullingResources = *Graph.AllocObject<FInstanceCullingResources>();
		auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(GetSceneUniforms(), CullingResources);
		const auto InitViewsTimingSink = RendererSamples::SceneInitViews.Get();
		const auto InitViewsStart = InitViewsTimingSink ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
		const auto Initialized = InitViews(Graph, Commands, Result, Histories, CullingResources, InstanceCullingManager);
		if (InitViewsTimingSink)
			InitViewsTimingSink(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - InitViewsStart).count());
		Result.Result = Initialized;
		if (Initialized == ERenderViewResult::Success)
		{
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
			if (Render(Graph, Commands, InstanceCullingManager))
			{
				auto Capture = Family.bCaptureGraph ? std::make_shared<FRDGCapture>() : nullptr;
				ExecuteGraph_RenderThread(Graph, Commands, Capture.get());
				Result.Result = ERenderViewResult::Success;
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
		FinishViews(Graph, Result);
		if (bCountInvocation && !Result.PerViewStatistics.empty())
			Result.PerViewStatistics.front().Summary.DrawCalls = Commands.GetNumRecordedDrawCommands() - DrawsBefore;
		return Result;
	}

	auto FSceneRenderer::FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result) -> void
	{
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			if (View.SceneResult != ERenderViewResult::Success) continue;
			FinishSubmission(View, Graph, Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr);
		}
		if (std::ranges::none_of(Views, [](const auto& View) { return View.SceneResult == ERenderViewResult::Success; }))
		{
			Result.Result = Views.front().SceneResult;
			Result.PerViewStatistics.clear();
			return;
		}
		if (Family.StatisticsScope == EViewStatisticsScope::PrimaryView && Views.front().SceneResult != ERenderViewResult::Success)
			Result.PerViewStatistics.clear();
		if (Result.GraphCapture && Views.front().SceneResult == ERenderViewResult::Success)
		{
			const auto& Primary = Views.front();
			const auto& Draws = Primary.Resolved.Scene.Receiver.StaticMeshes.Observations;
			Result.InstanceCulling.LocalDirectDraws = Draws.GBufferLocalDirectSubmissions;
			Result.InstanceCulling.IndirectDraws = Draws.GBufferIndirectSubmissions;
			if (auto Query = Primary.Observation.Telemetry.View.GBuffer.GPUCullingVisibility)
				Result.InstanceCulling.PollVisibility = [Query](FGPUCullingVisibilityCounts& Counts) {
					const auto State = Query->GetState();
					if (State == ERHIGPUReadbackState::Ready) Counts = Query->GetCounts().value();
					return State;
				};
		}
	}

	auto FSceneRenderer::SelectViewState_RenderThread(FViewInfo& ViewInfo) -> void
	{
		auto*& ViewState = ViewInfo.Transaction.ViewState;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		ViewState = Service.ViewStates.Find(ViewInfo.ViewStateId);
		if (ViewState != nullptr && ViewState->GetVolumetricCloudHistory().IsSubmissionActive())
		{
			TemporalContext.OutputWidth = Output.GetSizeX();
			TemporalContext.OutputHeight = Output.GetSizeY();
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
		auto*& ViewState = ViewInfo.Transaction.ViewState;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		if (ViewState != nullptr)
		{
			TemporalContext = ViewState->GetVolumetricCloudHistory().Begin(
				BuildSceneViewTemporalMetadata(
					ViewInfo, Scene, Output.GetSizeX(), Output.GetSizeY()
				),
				GRenderFrameCounterRenderThread, ViewInfo.bDiscardHistory
			);
		}
		else if (TemporalContext.Discontinuities
				 != ESceneViewDiscontinuity::DuplicateSubmission)
		{
			TemporalContext.OutputWidth = Output.GetSizeX();
			TemporalContext.OutputHeight = Output.GetSizeY();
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

	auto FSceneRenderer::PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
		FViewResourcePreparation& Demand, FInstanceCullingResources& CullingResources, bool bPrepareOnly) -> ERenderViewResult
	{
		FViewResourcePreparation::FBatch FeatureBatch(Demand);
		const bool bPrecache = Demand.Requests != nullptr;
		const auto& Qualification = ViewInfo.Logical.Qualification;
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		auto& FeaturePlan = ViewInfo.PipelineState;
		auto& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		auto& StaticMeshRenderer = Service.StaticMeshRenderer;
		auto& EditorAssistanceRenderer = Service.EditorAssistanceRenderer;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareFeatureResources");
			const RendererEditorAssistance::FRequest EditorAssistanceRequest =
				FEditorAssistanceRenderer::AnalyzeRequest(ViewInfo, Output.GetFormat());
			RendererEditorAssistance::FPrepared& PreparedEditorAssistance =
				ViewInfo.Logical.EditorAssistance;
			if (!EditorAssistanceRequest.IsEmpty())
				PreparedEditorAssistance = EditorAssistanceRenderer.Prepare_RenderThread(
					CommandList, ViewInfo, EditorAssistanceRequest);
			const auto OutputLoad = &ViewInfo != &Views.front() ? EPostProcessOutputLoad::Load
				: FamilyPipelineState.bFamilyOutput ? EPostProcessOutputLoad::ClearFamily : EPostProcessOutputLoad::ClearView;
			if (!Service.PostProcessRenderer.Prepare_RenderThread(CommandList, ViewInfo, Scene, Family.Options,
				Output.GetFormat(), OutputLoad, ResolvedSceneResources.PostProcess))
				return ERenderViewResult::RendererResourcesUnavailable;
			const bool bWantsProductionDeferred = FamilyPipelineState.UsesDeferredSceneColor();
			const bool bWantsIsolatedDeferred = ViewInfo.Logical.Requirements.bIsolatedDeferred;
			if (bWantsProductionDeferred && !PrepareSingleLayerWaterResources(CommandList, Service.FullscreenGeometry,
				PreparedView.Receiver.StaticMeshes, ResolvedSceneResources,
				!Qualification.Comparison.bDisableWaterReflections && Qualification.WaterVolumeReadback == EWaterVolumeReadback::None))
				return ERenderViewResult::RendererResourcesUnavailable;
			const FSceneTextureExtent OutputExtent{Output.GetSizeX(), Output.GetSizeY()};
			ResolvedSceneResources.ContactShadow = PrepareContactShadow_RenderThread(CommandList,
				Service.ContactShadowRenderer, ViewInfo, OutputExtent, FeaturePlan.ContactShadowRequest);
			ResolvedSceneResources.VolumetricCloudPasses = PrepareVolumetricCloudResources_RenderThread(CommandList,
				{.View = ViewInfo,
				 .Cloud = PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr,
				 .bHasMainDirectionalLight = ViewInfo.Logical.MainDirectionalLight != nullptr,
				 .Resolved = ResolvedSceneResources.VolumetricCloud ? &*ResolvedSceneResources.VolumetricCloud : nullptr,
				 .Faults = Qualification.Faults, .bAllowCompute = !Qualification.Comparison.bForceFragmentVolumetricCloud,
				 .OutputExtent = OutputExtent, .bProductionDeferred = bWantsProductionDeferred},
				Demand, Service.VolumetricCloudRenderer, Service.VolumetricCloudShadowRenderer);
			const FRHICapabilities* Capabilities = GDynamicRHI
				? GDynamicRHI->RHIGetCapabilities() : nullptr;
			ResolvedSceneResources.GBufferInstanceCullingMode = EInstanceCullingMode::Disabled;
			if (FeaturePlan.bNeedsGBuffer)
			{
				if (PreparedView.Receiver.StaticMeshes.GBufferLayout == EGBufferLayout::WithModelData
					&& (!Capabilities || Capabilities->MaxColorAttachments < 5))
					return ERenderViewResult::RendererResourcesUnavailable;
				if (Family.Options.bEnableGPUCulling)
				{
					ResolvedSceneResources.GBufferInstanceCullingMode = !Capabilities || !Capabilities->bSupportsIndirectDraw
						? EInstanceCullingMode::Unsupported
						: CullingResources.Prepare_RenderThread(Qualification.Faults.GPUCullingFailure, bPrecache)
							? EInstanceCullingMode::Enabled : EInstanceCullingMode::ResourcesUnavailable;
				}
				FeatureBatch.Observe(StaticMeshRenderer.PrepareGBufferPipelines_RenderThread(
					Service.GBufferRenderer, PreparedView.Receiver.StaticMeshes,
					ResolvedSceneResources.Receiver.StaticMeshes));
			}
			const auto& Receiver = PreparedView.Receiver.StaticMeshes;
			auto& ResolvedReceiver = ResolvedSceneResources.Receiver.StaticMeshes;
			const auto MeshCommands = bPrepareOnly
				? StaticMeshRenderer.CheckDrawCommands_RenderThread(CommandList, Scene, ViewInfo, Receiver, ResolvedReceiver)
				: StaticMeshRenderer.BindDrawCommands_RenderThread(CommandList, Scene, ViewInfo, Receiver, ResolvedReceiver,
					FStaticMeshRenderer::EGPUSceneBindingSource::RenderGraph, ResolvedSceneResources.Lighting.UniformBuffer, ResolvedSceneResources.Lighting.GetLocalRange());
			if (MeshCommands.Uniforms == FStaticMeshRenderer::EUniformPreparation::Failed)
				return ERenderViewResult::RendererResourcesUnavailable;
			FeatureBatch.Observe(MeshCommands.IsComplete());
			if (bWantsProductionDeferred || bWantsIsolatedDeferred)
			{
				FViewResourcePreparation::FBatch DeferredBatch(Demand);
				if (!Service.DeferredDirectionalLightingRenderer.EnsureResources_RenderThread(CommandList,
					DeferredBatch, bWantsProductionDeferred, bWantsIsolatedDeferred, ResolvedSceneResources.Lighting.bDrawLocalLightVolumes))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
			ResolvedSceneResources.AmbientOcclusion = PrepareAmbientOcclusion_RenderThread(CommandList,
				Service.GroundTruthAmbientOcclusionRenderer, Demand, Qualification.Faults, FeaturePlan.AmbientOcclusionRequest);
			if (FeaturePlan.bGBufferDebug
				&& !Service.GBufferDebugRenderer.EnsureResources_RenderThread(CommandList, bPrecache))
			{
				FeatureBatch.Observe(false);
				FeaturePlan.bGBufferDebug = false;
			}
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::ExecuteGraph_RenderThread(
		FRDGBuilder& Graph,
		FRHICommandListImmediate& CommandList,
		FRDGCapture* OutRenderGraphCapture
	) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ExecuteGraph");
		FGPUTimingQueryRHIRef Timing;
		if (Service.ViewGPUTimingSink && ShouldSampleRHIGPUTiming()) Timing = GDynamicRHI->RHICreateGPUTimingQuery();
		if (Timing) CommandList.BeginGPUTimingQuery(Timing);
		Graph.Execute(CommandList, &Service.RDGAllocator);
		if (Timing)
		{
			CommandList.EndGPUTimingQuery(Timing);
			Service.ViewGPUTimingSink(std::move(Timing));
		}
		// A whole-view GPU timing query prevents dispatch inside the graph.
		// Hand its closed prefix to RHI before later view/UI work is recorded.
		if (CommandList.IsRHIThreadEnabled() && CommandList.CanDispatchToRHIThread())
			CommandList.DispatchToRHIThread();
		PublishSceneRenderGraphDiagnostics(
			Graph, OutRenderGraphCapture);
	}
} // namespace Durin
