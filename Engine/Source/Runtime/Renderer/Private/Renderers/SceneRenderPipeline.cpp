#include "Renderers/RenderStageTimings.h"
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
		FSceneViewStatistics* OutStatistics, FViewResourcePreparation& Demand, bool bPrepareOnly) -> ERenderViewResult
	{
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
			FViewResourcePreparation::FBatch Batch(Demand);
			auto* DrawViewState = bPrepareOnly ? nullptr : Service.ViewStates.Find(ViewInfo.ViewStateId);
			Preparation = PrepareView_RenderThread(CommandList, ViewInfo, DrawViewState);
		}
		if (!Preparation) return Preparation.error();
		ViewInfo.Logical.PreparedView = std::move(*Preparation);
		const FSceneRenderPlan& PreparedView = *ViewInfo.Logical.PreparedView;
		ViewInfo.Features = BuildSceneFrameFeaturePlan(ViewInfo);
		const auto& Settings = PreparedView.PreparationConfig.Settings;
		if ((ViewInfo.Features.Deferred.bSceneColor ? !Settings.bHybrid : !Settings.bForward)
			|| ((ViewInfo.Features.RequiresDeferredInputs() || ViewInfo.Features.GBuffer.bEnabled) && !Settings.bHybrid))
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
		FViewResourcePreparation& Demand, bool bPrepareOnly) -> ERenderViewResult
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
				CommandList, ViewInfo, Scene, *Environment, ViewInfo.Features.Deferred.bSceneColor))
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
		if (Qualification.PendingPrimitive)
		{
			for (uint32 Index = 0; Index < PreparedView.Receiver.StaticMeshes.GetNumSections(); ++Index)
			{
				const auto& Draw = PreparedView.Receiver.StaticMeshes.GetDraw(Index);
				if (const auto* Primitive = PreparedView.Receiver.StaticMeshes.GetPrimitive(Draw);
					Primitive && Primitive->PrimitiveId.Value == *Qualification.PendingPrimitive)
					ViewInfo.Resolved.Scene.Receiver.StaticMeshes.Draws[Draw.ResolvedIndex].bReady = false;
			}
			Demand.Retry();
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
			Demand.Retry();
		}
		Timings.Next("PrepareFeatureResources");
		return PrepareFeatureResources_RenderThread(CommandList, ViewInfo, Demand, bPrepareOnly);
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

	auto FSceneRenderer::FinishSubmission(FViewInfo& ViewInfo, FRDGBuilder& Graph, FSceneViewStatistics* OutStatistics, std::string_view Scope) -> void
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
		ReduceStaticMeshTelemetry(ViewInfo.Logical.PreparedView->Receiver.StaticMeshes,
			ViewInfo.Resolved.Scene.Receiver.StaticMeshes, Telemetry.View);
		FSceneTelemetryPublication(Telemetry, OutStatistics).Commit();
		if (OutStatistics && !Scope.empty())
			for (const auto& Pass : Graph.GetPasses())
				if (Pass.Name.starts_with(Scope)) OutStatistics->Summary.DrawCalls += Pass.RecordedDraws;
	}

	auto FSceneRenderer::InitViewRectangles() -> ERenderViewResult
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
		}
		bFamilyOutput = Views.size() > 1 || Views.front().UnconstrainedViewRect != FullRect;

		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::PrepareFamilyResources(FRHICommandListImmediate& Commands, FViewResourcePreparation& Demand) -> ERenderViewResult
	{
		FPreparedShaderMapScope ShaderScope(true);
		auto Collected = InitViewRectangles();
		if (Collected != ERenderViewResult::Success) return Collected;

		size_t Count = 0;
		for (auto& View : Views)
		{
			Collected = CollectViewForSubmission(Commands, View, nullptr, Demand, true);
			if (Collected != ERenderViewResult::Success) break;
			++Count;
		}
		for (auto& View : std::span(Views).first(Count))
		{
			const auto Resolved = ResolveViewForSubmission(Commands, View, Demand, true);
			if (Resolved != ERenderViewResult::Success) return Resolved;
		}
		return Collected;
	}

	auto FSceneRenderer::InitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FHistoryCandidates& Histories) -> ERenderViewResult
	{
		const auto Layout = InitViewRectangles();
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
					: ResolveViewForSubmission(Commands, View, Prep.DrawDemand, false);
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
		Result.Result = Graph.ReadValueAfterExecute(OutputReady).Result;
		if (Result.Result != ERenderViewResult::Success)
		{
			Result.PerViewStatistics.clear();
			return;
		}
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			const auto Scope = bFamilyOutput ? std::format("View[{}]/", Index) : std::string{};
			FinishSubmission(Views[Index], Graph,
				Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr, Scope);
		}
		if (!Result.PerViewStatistics.empty() && Views.size() == 1)
			Result.PerViewStatistics.front().Summary.DrawCalls = RecordedDraws;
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

	auto FSceneRenderer::PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, FViewResourcePreparation& Demand, bool bPrepareOnly) -> ERenderViewResult
	{
		FViewResourcePreparation::FBatch FeatureBatch(Demand);
		const bool bPrecache = Demand.Requests != nullptr;
		const auto& Qualification = ViewInfo.Logical.Qualification;
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		auto& FeaturePlan = ViewInfo.Features;
		auto& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		auto& StaticMeshRenderer = Service.StaticMeshRenderer;
		auto& EditorAssistanceRenderer = Service.EditorAssistanceRenderer;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareFeatureResources");
			const RenderTargetLayouts::EViewportOutput ViewportOutput =
				GetViewportOutput(Family.bPresentOutput);
			const RendererEditorAssistance::FRequest EditorAssistanceRequest =
				FEditorAssistanceRenderer::AnalyzeRequest(ViewInfo, ViewportOutput, {},
					Output.GetFormat());
			RendererEditorAssistance::FPrepared& PreparedEditorAssistance =
				ViewInfo.Logical.EditorAssistance;
			if (!EditorAssistanceRequest.IsEmpty())
				PreparedEditorAssistance = EditorAssistanceRenderer.Prepare_RenderThread(
					CommandList, ViewInfo, EditorAssistanceRequest);
			const auto OutputLoad = &ViewInfo != &Views.front() ? EPostProcessOutputLoad::Load
				: bFamilyOutput ? EPostProcessOutputLoad::ClearFamily : EPostProcessOutputLoad::ClearView;
			if (!Service.PostProcessRenderer.Prepare_RenderThread(CommandList, ViewInfo, Scene, Family.Options,
				Output.GetFormat(), OutputLoad, ResolvedSceneResources.PostProcess))
				return ERenderViewResult::RendererResourcesUnavailable;
			const bool bWantsProductionDeferred =
				FeaturePlan.Deferred.bSceneColor;
			if (bWantsProductionDeferred
				&& !StaticMeshRenderer.PrepareHybridRetainedResources_RenderThread(
						PreparedView.Receiver.StaticMeshes,
						ResolvedSceneResources.Receiver.StaticMeshes
					))
				FeatureBatch.Observe(false);
			if (bWantsProductionDeferred && !PrepareSingleLayerWaterResources(CommandList, Service.FullscreenGeometry,
				PreparedView.Receiver.StaticMeshes, ResolvedSceneResources, Qualification))
				return ERenderViewResult::RendererResourcesUnavailable;
			const bool bNeedsGBuffer = FeaturePlan.GBuffer.bEnabled;
			if (FeaturePlan.ContactVisibility.bEnabled)
			{
				FeaturePlan.ContactVisibility.Decision = Service.ContactShadowRenderer.PrepareRoute_RenderThread(
					CommandList, ViewInfo, PreparedView.DirectionalShadow->View.LightDirection,
					Output.GetSizeX(), Output.GetSizeY(), Qualification.bForceFragmentContactVisibility);
			}
			PrepareVolumetricCloudResources(CommandList, ViewInfo, {Output.GetSizeX(), Output.GetSizeY()}, Demand,
				Service.VolumetricCloudRenderer, Service.VolumetricCloudShadowRenderer);
			const FRHICapabilities* Capabilities = GDynamicRHI
				? GDynamicRHI->RHIGetCapabilities() : nullptr;
			if (FeaturePlan.GBuffer.Layout == EGBufferLayout::WithModelData
				&& (!Capabilities || Capabilities->MaxColorAttachments < 5))
				return ERenderViewResult::RendererResourcesUnavailable;
			FeaturePlan.GBuffer.InstanceCullingMode = EInstanceCullingMode::Disabled;
			if (FeaturePlan.GBuffer.bEnabled && Family.Options.bEnableGPUCulling)
			{
				FeaturePlan.GBuffer.InstanceCullingMode = !Capabilities || !Capabilities->bSupportsIndirectDraw
					? EInstanceCullingMode::Unsupported
					: Service.InstanceCullingManager.EnsureResources_RenderThread(Qualification.GPUCullingFailure, bPrecache)
						? EInstanceCullingMode::Enabled : EInstanceCullingMode::ResourcesUnavailable;
			}
			if (FeaturePlan.GBuffer.bEnabled)
				FeatureBatch.Observe(StaticMeshRenderer.PrepareGBufferPipelines_RenderThread(
					Service.GBufferRenderer, PreparedView.Receiver.StaticMeshes,
					ResolvedSceneResources.Receiver.StaticMeshes, FeaturePlan.GBuffer.Layout));
			const auto& Receiver = PreparedView.Receiver.StaticMeshes;
			auto& ResolvedReceiver = ResolvedSceneResources.Receiver.StaticMeshes;
			const FStaticMeshRenderer::FCommandPreparation Passes{.bProductionDeferred = bWantsProductionDeferred, .bGBuffer = bNeedsGBuffer};
			const auto MeshCommands = bPrepareOnly
				? StaticMeshRenderer.CheckDrawCommands_RenderThread(CommandList, Scene, ViewInfo, Receiver, ResolvedReceiver, Passes)
				: StaticMeshRenderer.BindDrawCommands_RenderThread(CommandList, Scene, ViewInfo, Receiver, ResolvedReceiver, Passes,
					ResolvedSceneResources.Lighting.UniformBuffer, ResolvedSceneResources.Lighting.GetLocalRange());
			if (MeshCommands.Uniforms == FStaticMeshRenderer::EUniformPreparation::Failed)
				return ERenderViewResult::RendererResourcesUnavailable;
			FeatureBatch.Observe(MeshCommands.IsComplete());
			if (FeaturePlan.Deferred.IsEnabled())
			{
				FViewResourcePreparation::FBatch DeferredBatch(Demand);
				if (!Service.DeferredDirectionalLightingRenderer.EnsureResources_RenderThread(CommandList,
					DeferredBatch, bWantsProductionDeferred, FeaturePlan.Deferred.bIsolated))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
			if (FeaturePlan.AmbientOcclusion.bEnabled)
			{
				FViewResourcePreparation::FBatch AOBatch(Demand);
				if (Qualification.ApplyPreparationPending(EScenePreparationPending::AmbientOcclusion)
					|| !Service.GroundTruthAmbientOcclusionRenderer.EnsureResources_RenderThread(CommandList,
						AOBatch, FeaturePlan.AmbientOcclusion.Quality))
				{
					FeaturePlan.AmbientOcclusion.bEnabled = false;
				}
			}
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
