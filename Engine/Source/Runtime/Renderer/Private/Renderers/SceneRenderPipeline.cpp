#include "Renderers/RenderStageTimings.h"
#include "RenderResourcePreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/GBufferDebugRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/InstanceCulling.h"
#include "GPUScene.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/DeferredLighting.h"
#include "Resources/RendererResources.h"
#include "Materials/MaterialRenderProxy.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"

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

	auto FSceneRenderer::CollectViewForSubmission(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
		FSceneViewStatistics* OutStatistics) -> ERenderViewResult
	{
		RendererPrivate::FRenderStageTimings Timings("RenderView",
			GRenderFrameCounterRenderThread <= 5 ? 0.0 : 20.0);
		check(IsInRenderingThread());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderView");

		// A collection callback may change qualification policy for the next view.
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const bool bObserveViewTelemetry = IsViewRenderTelemetryObserved();
		const bool bCapturePrimary = Family.bCaptureGraph && &ViewInfo == &Views.front();
		ViewInfo.Observation.MeshDrawCommandStats = RendererPrivate::FMeshDrawCommandStatsManager({
			.bDrawStats = OutStatistics || bObserveViewTelemetry || bCapturePrimary,
			.bGPUVisibility = bCapturePrimary});
		Telemetry.View.VolumetricCloud.VolumetricCloudQuality =
			CanonicalizeVolumetricCloudQuality(ViewInfo.Settings.VolumetricCloud.Quality);
		Telemetry.View.VolumetricCloud.VolumetricCloudDebugMode =
			CanonicalizeVolumetricCloudDebugMode(ViewInfo.Settings.VolumetricCloud.DebugMode);

		Timings.Next("PrepareView");
		const auto Preparation = PrepareView_RenderThread(CommandList, ViewInfo);
		if (Preparation != ERenderViewResult::Success) return Preparation;
		FSceneRenderPlan& PreparedView = *ViewInfo.Logical.PreparedView;
		ViewInfo.PipelineState = BuildPerViewPipelineState(ViewInfo);
		const auto& Settings = PreparedView.PreparationConfig.Settings;
		if ((!FamilyPipelineState.UsesDeferredSceneColor() && !Settings.bForward)
			|| (ViewInfo.PipelineState.bNeedsGBuffer && !Settings.bHybrid))
			return ERenderViewResult::RendererResourcesUnavailable;
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::ResolveViewForSubmission(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult
	{
		RendererPrivate::FRenderStageTimings Timings("ResolveView");
		Timings.Next("ResolveSceneResources");
		const auto ResolutionResult = ResolveSceneRenderResources_RenderThread(CommandList, ViewInfo);
		if (ResolutionResult != ERenderViewResult::Success) return ResolutionResult;
		Timings.Next("ViewState");
		auto* ViewState = ViewInfo.Transaction.ViewState;
		// Route preparation only needs the sampling sequence. Do not begin history
		// mutation while resource routes and component admission are being decided.
		if (ViewState) ViewInfo.Transaction.Temporal.SuccessfulSequence = ViewState->GetVolumetricCloudHistory().GetSuccessfulSequence();
		Timings.Next("PrepareFeatureResources");
		return PrepareFeatureResources_RenderThread(CommandList, ViewInfo);
	}

	auto FSceneRenderer::SetupMeshDrawCommands(FRDGBuilder& Graph, FViewInfo& ViewInfo,
		FInstanceCullingResources& CullingResources, FInstanceCullingManager& Manager) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SetupMeshDrawCommands");
		const auto& Options = Family.Options;
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		auto& ViewPlan = *ViewInfo.Logical.PreparedView;
		auto& SceneResources = ViewInfo.Resolved.Scene;
		auto& ReceiverMeshes = SceneResources.Receiver.StaticMeshes;
		const auto SceneBuffer = Manager.SceneUniforms.GetBuffer(Graph);
		const uint32 InstanceCount = SceneBuffer.operator->() ? SceneBuffer->GPUSceneNumAllocatedInstances : 0;
		Telemetry.View.StaticMesh.WithheldPrimitives = AdmitStaticMeshDraws(ViewPlan.Receiver.StaticMeshes, ReceiverMeshes);
		using RendererPrivate::EMeshPipelinePass;
		const auto SetupPass = [&](const FPreparedStaticMeshView& Meshes, FResolvedStaticMeshView& Draws,
			EMeshPipelinePass Pass, const FSceneView& View, FInstanceCullingDrawParams& Output,
			FInstanceCullingTelemetry& Stats) {
			const bool bGBuffer = Pass == EMeshPipelinePass::GBuffer;
			const bool bCullInstances = bGBuffer && Options.bEnableGPUCulling;
			std::shared_ptr<FInstanceCullingContext> Context;
			if (bGBuffer ? ViewInfo.PipelineState.bNeedsGBuffer : !std::as_const(Draws).GetMeshDrawCommandPass(Pass).GetMeshDrawCommands().empty())
			{
				if (bCullInstances) ++Stats.GPUCullingRequestedViews;
				else ++Stats.GPUCullingPolicyDisabledViews;
				const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
				if (!Caps || !Caps->bSupportsIndirectDraw) ++Stats.GPUCullingUnsupportedViews;
				else if (!CullingResources.Prepare_RenderThread()) ++Stats.GPUCullingResourcesUnavailableViews;
				else
					Context = Manager.CreateContext(Manager.RegisterView(View, bCullInstances ? ViewPlan.Receiver.CullingFrustum : std::nullopt),
						Pass, bCullInstances);
			}
			if (!RendererPrivate::DispatchMeshDrawCommands(Graph, Meshes, Draws, GPUSceneDynamicContext,
				Options.bEnableDynamicInstancing, InstanceCount, Context)) return false;
			Manager.AddBatch(Draws, Context.get(), Stats, Output, Options.bEnableAsyncCompute,
				bCullInstances && ViewInfo.Observation.MeshDrawCommandStats.CollectGPUVisibilityStats());
			return true;
		};
		if (!SetupPass(ViewPlan.Receiver.StaticMeshes, ReceiverMeshes, EMeshPipelinePass::GBuffer, ViewInfo,
			SceneResources.GBufferInstanceCulling, Telemetry.View.GBuffer))
			return ERenderViewResult::RendererResourcesUnavailable;
		for (size_t I = 0; I < ViewPlan.DirectionalShadows.size(); ++I)
		{
			auto& Shadow = ViewPlan.DirectionalShadows[I];
			auto& Resolved = ViewInfo.Resolved.Scene.DirectionalShadows[I];
			if (!Resolved.IsEnabled()) continue;
			for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
			{
				auto& Meshes = Shadow.StaticMeshes[Cascade];
				auto& Draws = Resolved.StaticMeshes[Cascade];
				Telemetry.View.DirectionalShadow.ShadowCascades[Cascade].WithheldPrimitives += AdmitStaticMeshDraws(Meshes, Draws);
				if (!SetupPass(Meshes, Draws, EMeshPipelinePass::ShadowDepth, Shadow.View.Cascades[Cascade].CasterView,
					Resolved.InstanceCulling[Cascade], Telemetry.View.ShadowDepth))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::LaunchVisibilityAndPrepareLights(FVisibilityTaskData& Visibility) -> bool
	{
		for (auto& View : Views)
			View.Logical.Requirements = BuildSceneViewRequirements(View, Family.Options);
		if (!Scene) return true;
		// HZB eligibility shares packed flag bytes with frustum readers.
		for (auto& View : Views)
		{
			auto& History = View.Logical.Visibility.Occlusion;
			History.reset();
			auto* State = View.Transaction.ViewState;
			if (!State) continue;
			if (!Family.Options.bEnableOcclusionHistory || !View.Settings.Mode.bEnableOcclusionCulling
				|| !View.Logical.Requirements.MainViewCulling.Frustum)
			{
				State->HZBOcclusionTester.Invalidate();
				continue;
			}
			Scene->UpdatePrimitiveOcclusion_RenderThread();
			History = State->HZBOcclusionTester.BeginView(View, *Scene, SharedResources.Coordinator.GetGeneration_RenderThread(),
				Output.GetSizeX(), Output.GetSizeY(), GRenderFrameCounterRenderThread, FTime::Seconds());
		}
		Visibility.LaunchVisibilityTasks(*Scene, Views);
		const auto GatherSample = RendererSamples::LocalLightGather.Get();
		const auto Start = GatherSample ? FTime::Nanoseconds() : 0;
		if (!Visibility.FinishLightVisibility()) return false;
		GatherAndSortLights(SortedLights);
		for (auto& View : Views)
		{
			View.UpdateLocalLightCounts(SortedLights);
			View.SelectDirectionalLights(SortedLights);
		}
		if (GatherSample) GatherSample(FTime::Nanoseconds() - Start);
		return true;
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

	auto FSceneRenderer::BeginInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result) -> ERenderViewResult
	{
		const auto Layout = InitFamilyLayout();
		if (Layout != ERenderViewResult::Success) return Layout;
		auto Publication = Scene ? Scene->UpdateAllPrimitiveSceneInfos(Graph, SharedResources) : Tasks::FTask{};
		for (auto& View : Views) BeginViewSubmission_RenderThread(View);
		FVisibilityTaskData Visibility(std::move(Publication),
			FamilyPipelineState.UsesDeferredSceneColor() && Family.Options.bEnableDynamicInstancing);
		if (!LaunchVisibilityAndPrepareLights(Visibility)) return ERenderViewResult::RendererResourcesUnavailable;
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			if (Scene && !Visibility.ProcessRenderThreadTasks(Index))
				return ERenderViewResult::RendererResourcesUnavailable;
			const auto Collected = CollectViewForSubmission(Commands, View, Statistics);
			if (Collected != ERenderViewResult::Success) return Collected;
		}
		Visibility.Finish();
		SharedResources.DirectionalShadowRenderer.Trim_RenderThread(Views);
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::EndInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FInstanceCullingResources& CullingResources, FInstanceCullingManager& InstanceCullingManager) -> ERenderViewResult
	{
		// Freeze one shared scene revision only after the family mesh prerequisites.
		if (!PrepareFamilyMeshes(Commands)) return ERenderViewResult::RendererResourcesUnavailable;
		for (auto& View : Views)
		{
			const auto CollectionResult = FinishViewCollection(View);
			if (CollectionResult != ERenderViewResult::Success) return CollectionResult;
		}
		// Dynamic providers and post process materials can first appear during view collection.
		for (const auto& View : Views)
			if (auto& Proxy = View.Settings.PostProcess.Material) Proxy->EvaluateUniformExpressions_RenderThread();
		SharedResources.SurfaceMaterials.UpdateDeferredMaterials(Commands);
		// World ticks already service their scene at frame start. Direct draws service
		// it once for the family before any view resolves its environment binding.
		if (Scene && Scene->SkyLighting->WorldUpdateFrame != GRenderFrameCounterRenderThread)
		{
			SharedResources.UpdateSkyLighting_RenderThread(Commands, *Scene);
		}
		if (!GPUSceneDynamicContext.Upload(Graph)) return ERenderViewResult::RendererResourcesUnavailable;
		SceneUniforms.Set(GPUSceneDynamicContext.GetGPUScene());
		// Start every view's dynamic command builds before admission consumes their results.
		for (auto& View : Views)
		{
			const auto Outcome = ResolveViewForSubmission(Commands, View);
			if (Outcome != ERenderViewResult::Success) return Outcome;
		}
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			const auto DrawSetup = SetupMeshDrawCommands(Graph, View, CullingResources, InstanceCullingManager);
			if (DrawSetup != ERenderViewResult::Success) return DrawSetup;
			auto& ResolvedScene = View.Resolved.Scene;
			if (FamilyPipelineState.UsesDeferredSceneColor() && !PrepareSingleLayerWaterResources(Commands,
				SharedResources.FullscreenGeometry, View.Logical.PreparedView->Receiver.StaticMeshes, ResolvedScene,
				Family.Options.bEnableWaterReflections))
				return ERenderViewResult::RendererResourcesUnavailable;
			if (Index == 0) Result.bPrimaryViewHasEnvironment = ResolvedScene.Receiver.StaticMeshes.Environment != nullptr;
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
		const uint64 DrawsBefore = bCountInvocation ? Commands.WaitAndGetNumRecordedDrawCommands() : 0;
		struct FViewSubmissions
		{
			std::span<FViewInfo> ActiveViews;
			~FViewSubmissions()
			{
				for (auto& View : ActiveViews)
				{
					// An aborted launch can still own caster readers and mesh writers.
					View.Logical.MeshPreparation.reset();
					if (auto* State = std::exchange(View.Transaction.ViewState, nullptr))
						State->EndSubmission();
				}
			}
		} Submissions{Views};
		FRDGBuilder Graph;
		if (Family.bCaptureGraph) Graph.BeginCapture();
		if (Views.size() > 1)
			for (size_t Index = 0; Index < Result.PerViewStatistics.size(); ++Index)
				Views[Index].Observation.DrawCounter = Graph.AllocObject<FRHIDrawCounter>();
		auto& CullingResources = *Graph.AllocObject<FInstanceCullingResources>();
		auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(Graph, GetSceneUniforms(), CullingResources);
		const auto InitViewsTimingSink = RendererSamples::SceneInitViews.Get();
		const auto InitViewsStart = InitViewsTimingSink ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
		auto Initialized = BeginInitViews(Graph, Commands, Result);
		// Collection can overlap cache publication. Resolve and abort cleanup both need it complete.
		if (Scene) Scene->WaitForCacheMeshDrawCommandsTask();
		if (Initialized == ERenderViewResult::Success)
			Initialized = EndInitViews(Graph, Commands, Result, CullingResources, InstanceCullingManager);
		if (auto* Counts = RendererPrivate::GetMeshWorkCounts()) Counts->Report();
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
		// Finalize the family upload even when setup or graph authoring stopped early.
		if (!GPUSceneDynamicContext.RegisterGraphUse(Graph) && Result.Result == ERenderViewResult::Success)
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		if (Result.Result != ERenderViewResult::Success)
		{
			Result.PerViewStatistics.clear();
			return Result;
		}
		FinishViews(Result);
		if (bCountInvocation && !Result.PerViewStatistics.empty())
			Result.PerViewStatistics.front().Summary.DrawCalls = Commands.WaitAndGetNumRecordedDrawCommands() - DrawsBefore;
		return Result;
	}

	auto FSceneRenderer::FinishViews(FSceneViewFamilyResult& Result) -> void
	{
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			if (View.SceneResult != ERenderViewResult::Success) continue;
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			View.Observation.Telemetry.Publish(*View.Logical.PreparedView, View, SortedLights, Statistics);
			if (Statistics && View.Observation.DrawCounter)
				Statistics->Summary.DrawCalls = View.Observation.DrawCounter->GetDrawCount();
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

	auto FSceneRenderer::BeginViewSubmission_RenderThread(FViewInfo& ViewInfo) -> void
	{
		auto*& ViewState = ViewInfo.Transaction.ViewState;
		auto& TemporalContext = ViewInfo.Transaction.Temporal;
		ViewState = SharedResources.ViewStates.Find(ViewInfo.ViewStateId);
		if (ViewState && !ViewState->TryBeginSubmission())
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

	auto FSceneRenderer::PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult
	{
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		auto& FeaturePlan = ViewInfo.PipelineState;
		auto& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		auto& StaticMeshRenderer = SharedResources.StaticMeshRenderer;
		auto& EditorAssistanceRenderer = SharedResources.EditorAssistanceRenderer;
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
			if (!PostProcess::Prepare(CommandList, SharedResources.FullscreenGeometry, SharedResources.PostProcess,
				SharedResources.SurfaceMaterials, ViewInfo, Scene, Family.Options,
				Output.GetFormat(), OutputLoad, ResolvedSceneResources.PostProcess))
				return ERenderViewResult::RendererResourcesUnavailable;
			const bool bWantsProductionDeferred = FamilyPipelineState.UsesDeferredSceneColor();
			const bool bWantsIsolatedDeferred = ViewInfo.Logical.Requirements.bIsolatedDeferred;
			const FSceneTextureExtent OutputExtent{Output.GetSizeX(), Output.GetSizeY()};
			ResolvedSceneResources.ContactShadow = PrepareContactShadow_RenderThread(CommandList,
				SharedResources.FullscreenGeometry, ViewInfo, OutputExtent, FeaturePlan.ContactShadowRequest);
			ResolvedSceneResources.VolumetricCloudPasses = PrepareVolumetricCloudResources_RenderThread(CommandList,
				{.View = ViewInfo,
				 .Cloud = PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr,
				 .bHasCloudShadowLight = std::ranges::any_of(ViewInfo.AtmosphereLights, FViewInfo::CastsCloudShadow),
				 .Resolved = ResolvedSceneResources.VolumetricCloud ? &*ResolvedSceneResources.VolumetricCloud : nullptr,
				 .bAllowCompute = Family.Options.bAllowVolumetricCloudCompute,
				 .OutputExtent = OutputExtent, .bProductionDeferred = bWantsProductionDeferred},
				SharedResources.VolumetricCloudRenderer, SharedResources.VolumetricCloudShadowRenderer);
			const FRHICapabilities* Capabilities = GDynamicRHI
				? GDynamicRHI->RHIGetCapabilities() : nullptr;
			if (FeaturePlan.bNeedsGBuffer)
			{
				if (PreparedView.Receiver.StaticMeshes.GBufferLayout == EGBufferLayout::WithModelData
					&& (!Capabilities || Capabilities->MaxColorAttachments < 5))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
			const auto& Receiver = PreparedView.Receiver.StaticMeshes;
			auto& ResolvedReceiver = ResolvedSceneResources.Receiver.StaticMeshes;
			const auto MeshCommands = StaticMeshRenderer.PrepareDrawCommands_RenderThread(CommandList, Scene, Receiver,
				ResolvedReceiver, GPUSceneDynamicContext, FeaturePlan.bNeedsGBuffer
					? FStaticMeshRenderer::EViewPasses::ReceiverWithGBuffer : FStaticMeshRenderer::EViewPasses::Receiver);
			if (MeshCommands == FStaticMeshRenderer::EUniformPreparation::Failed)
				return ERenderViewResult::RendererResourcesUnavailable;
			if (bWantsProductionDeferred || bWantsIsolatedDeferred)
			{
				if (!DeferredLighting::PrepareResources(CommandList, SharedResources.FullscreenGeometry, SharedResources.DeferredLighting,
					bWantsProductionDeferred, bWantsIsolatedDeferred, ViewInfo.NumStandardDeferredLights() != 0))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
			ResolvedSceneResources.AmbientOcclusion = PrepareAmbientOcclusion_RenderThread(CommandList,
				SharedResources.FullscreenGeometry, FeaturePlan.AmbientOcclusionRequest);
			if (FeaturePlan.bGBufferDebug
				&& !PrepareGBufferDebug_RenderThread(CommandList, SharedResources.FullscreenGeometry))
			{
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
		if (SharedResources.ViewGPUTimingSink && ShouldSampleRHIGPUTiming()) Timing = GDynamicRHI->RHICreateGPUTimingQuery();
		if (Timing) CommandList.BeginGPUTimingQuery(Timing);
		Graph.Execute(CommandList, &SharedResources.RDGAllocator);
		if (Timing)
		{
			CommandList.EndGPUTimingQuery(Timing);
			SharedResources.ViewGPUTimingSink(std::move(Timing));
		}
		// A whole-view GPU timing query prevents dispatch inside the graph.
		// Hand its closed prefix to RHI before later view/UI work is recorded.
		if (CommandList.IsRHIThreadEnabled() && CommandList.CanDispatchToRHIThread())
			CommandList.DispatchToRHIThread();
		PublishSceneRenderGraphDiagnostics(
			Graph, OutRenderGraphCapture);
	}
} // namespace Durin
