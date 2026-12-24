#include "Renderers/RenderStageTimings.h"
#include "RenderResourcePreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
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
	auto RendererPrivate::GetLastMeshWorkSample() -> const FMeshWorkSample*
	{
		check(IsInRenderingThread());
		const auto* Counts = GetMeshWorkCounts();
		return Counts ? &Counts->Last : nullptr;
	}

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
		if (FamilyPipelineState.UsesDeferredSceneColor() ? !Settings.bHybrid : !Settings.bForward)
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
		auto& ReceiverMeshes = SceneResources.Receiver;
		const auto SceneBuffer = Manager.SceneUniforms.GetBuffer(Graph);
		const uint32 InstanceCount = SceneBuffer.operator->() ? SceneBuffer->GPUSceneNumAllocatedInstances : 0;
		using RendererPrivate::EMeshPipelinePass;
		const auto SetupPass = [&](FMeshDrawCommandPassSet& Draws,
			EMeshPipelinePass Pass, const FSceneView& View, FInstanceCullingDrawParams& Output,
			FInstanceCullingTelemetry& Stats) {
			const bool bGBuffer = Pass == EMeshPipelinePass::GBuffer;
			const bool bCullInstances = bGBuffer && Options.bEnableGPUCulling;
			std::shared_ptr<FInstanceCullingContext> Context;
			if (bGBuffer ? FamilyPipelineState.UsesDeferredSceneColor() : std::as_const(Draws).Get(Pass).GetMaxNumDraws() != 0)
			{
				if (bCullInstances) ++Stats.GPUCullingRequestedViews;
				else ++Stats.GPUCullingPolicyDisabledViews;
				const auto* Caps = GDynamicRHI->RHIGetCapabilities();
				if (!Caps || !Caps->bSupportsIndirectDraw) ++Stats.GPUCullingUnsupportedViews;
				else if (!CullingResources.Prepare_RenderThread()) ++Stats.GPUCullingResourcesUnavailableViews;
				else
					Context = Manager.CreateContext(Manager.RegisterView(View, bCullInstances ? ViewInfo.Logical.MainViewCulling.Frustum : std::nullopt),
						Pass, bCullInstances);
			}
			if (!RendererPrivate::DispatchInstanceSetup(Graph, Draws, GPUSceneDynamicContext,
				Options.bEnableDynamicInstancing, InstanceCount, Context)) return false;
			Manager.AddBatch(Draws, Pass, Stats, Output, Options.bEnableAsyncCompute,
				bCullInstances && ViewInfo.Observation.MeshDrawCommandStats.CollectGPUVisibilityStats());
			return true;
		};
		if (!SetupPass(ReceiverMeshes, EMeshPipelinePass::GBuffer, ViewInfo,
			SceneResources.GBufferInstanceCulling, Telemetry.View.GBuffer))
			return ERenderViewResult::RendererResourcesUnavailable;
		for (size_t I = 0; I < ViewPlan.DirectionalShadows.size(); ++I)
		{
			auto& Shadow = ViewPlan.DirectionalShadows[I];
			auto& Resolved = ViewInfo.Resolved.Scene.DirectionalShadows[I];
			if (!Resolved.IsEnabled()) continue;
			for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
			{
				auto& Draws = Resolved.Cascades[Cascade].Passes;
				if (!SetupPass(Draws, EMeshPipelinePass::ShadowDepth, Shadow.View.Cascades[Cascade].CasterView,
					Resolved.Cascades[Cascade].InstanceCulling, Telemetry.View.ShadowDepth))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::LaunchVisibilityAndPrepareLights(FVisibilityTaskData& Visibility) -> bool
	{
		for (auto& View : Views)
		{
			if (View.Settings.bVisualizeBuffer)
			{
				// Mask competing diagnostics on the submitted copy only.
				View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
				View.Settings.DirectionalShadow.bShowContactDebug = false;
				View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Lit;
			}
			View.Logical.MainViewCulling = ResolveMainViewCullingPolicy(View);
		}
		if (!Scene) return true;
		// HZB eligibility shares packed flag bytes with frustum readers.
		for (auto& View : Views)
		{
			auto& History = View.Logical.Visibility.Occlusion;
			History.reset();
			auto* State = View.Transaction.ViewState;
			if (!State) continue;
			if (!Family.Options.bEnableOcclusionHistory || !View.Settings.Mode.bEnableOcclusionCulling
				|| !View.Logical.MainViewCulling.Frustum)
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
				if ((View.State && View.State == Prior.State)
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
		if (!Scene) return ERenderViewResult::RendererResourcesUnavailable;
		// A direct sky capture can publish scene updates itself. Finish it before
		// visibility and shadow tasks borrow packed scene arrays.
		if (Scene->SkyLighting->WorldUpdateFrame != GRenderFrameCounterRenderThread)
			SharedResources.UpdateSkyLighting_RenderThread(Commands, *Scene);
		auto Publication = Scene->UpdateAllPrimitiveSceneInfos(Graph, SharedResources);
		// Freeze view inputs before either visibility or a fitted caster view reads them.
		for (auto& ViewInfo : Views)
		{
			BeginViewSubmission_RenderThread(ViewInfo);
			auto& PreparedView = ViewInfo.Logical.PreparedView.emplace();
			PreparedView.PreparationConfig = SharedResources.GetPreparationConfig_RenderThread(Scene->GetFeatureLevel());
			if (!PreparedView.PreparationConfig.Version
				|| (ViewInfo.Settings.Mode.RasterMode == ERasterMode::Wireframe
					&& !PreparedView.PreparationConfig.bSupportsWireframe))
				return ERenderViewResult::RendererResourcesUnavailable;
			ViewInfo.FeatureLevel = PreparedView.PreparationConfig.FeatureLevel;
			if (!std::isfinite(ViewInfo.MaterialTimeSeconds)
				|| ViewInfo.MaterialTimeSeconds < 0.0)
				ViewInfo.MaterialTimeSeconds = FTime::Seconds() - GStartTime;
		}
		FVisibilityTaskData Visibility(Publication,
			FamilyPipelineState.UsesDeferredSceneColor() && Family.Options.bEnableDynamicInstancing);
		if (!LaunchVisibilityAndPrepareLights(Visibility)) return ERenderViewResult::RendererResourcesUnavailable;
		for (auto& View : Views) LaunchShadowGather(View, Publication);
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			if (!Visibility.ProcessRenderThreadTasks(Index))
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
		// Dynamic providers and post process materials can first appear during view collection.
		for (const auto& View : Views)
		{
			for (const auto& Node : View.GetPostProcessMaterials())
				if (Node.Material) Node.Material->EvaluateUniformExpressions_RenderThread();
			for (const auto& Entry : View.GetBufferVisualizationSettings().Materials)
				if (Entry.Material) Entry.Material->EvaluateUniformExpressions_RenderThread();
		}
		SharedResources.SurfaceMaterials.UpdateDeferredMaterials(Commands);
		for (auto& View : Views)
		{
			auto& Receiver = View.Resolved.Scene.Receiver;
			if (!SharedResources.StaticMeshRenderer.BuildMeshPasses(Commands, *Scene, View, View.Logical.Visibility,
				GPUSceneDynamicContext, Receiver, ERenderPreparationMode::Full))
				return ERenderViewResult::RendererResourcesUnavailable;
		}
		// All receivers have dispatched setup. Join only the view being consumed.
		// BuildMeshPasses publishes late material requests before retaining uniforms.
		for (auto& View : Views)
		{
			auto& Gather = View.Logical.ShadowGather;
			if (!Gather.IsValid()) continue;
			if (!Gather.GetResult()) return ERenderViewResult::RendererResourcesUnavailable;
			Gather = {};
			auto& PreparedView = *View.Logical.PreparedView;
			auto& ResolvedSceneResources = View.Resolved.Scene;
			for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
			{
				auto& Shadow = PreparedView.DirectionalShadows[I];
				for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
				{
					auto& Resolved = ResolvedSceneResources.DirectionalShadows[I].Cascades[Cascade];
					const auto Start = FTime::Nanoseconds();
					const auto& Projection = Shadow.View.Cascades[Cascade];
					auto Packets = std::move(Resolved.Casters);
					FSceneVisibilityResult Selection;
					Selection.PersistentRevision = View.Logical.Visibility.PersistentRevision;
					Selection.CommandPackets.reserve(Packets.size());
					for (auto& Packet : Packets)
					{
						Packet.GatherThreadBound(Projection.CasterView);
						Selection.NumDynamicPrimitives += Packet.NumDynamicPrimitives;
						if (Packet.Commands) Selection.CommandPackets.push_back(std::move(Packet.Commands));
						for (auto& [Info, Item] : Packet.Builds) Selection.BuildRequests.push_back({Info, &Item});
					}
					const auto& Bias = Projection.Bias;
					const bool Built = SharedResources.StaticMeshRenderer.BuildMeshPasses(Commands, *Scene, Projection.CasterView,
						Selection, GPUSceneDynamicContext, Resolved.Passes, ERenderPreparationMode::ShadowDepth,
						std::array{Bias.RasterConstant, Bias.RasterSlope, Bias.RasterClamp});
					auto& Stats = View.Observation.Telemetry.View.DirectionalShadow;
					const auto Duration = FTime::Nanoseconds() - Start;
					Stats.ShadowStaticSplinePreparationNanoseconds += Duration;
					Stats.ShadowLogicalPreparationNanoseconds += Duration;
					if (!Built) return ERenderViewResult::RendererResourcesUnavailable;
				}
			}
		}
		// All dynamic rows must exist before freezing the shared upload. Command ordering
		// uses only pass-local inputs and can still be running at this point.
		if (!GPUSceneDynamicContext.Upload(Graph)) return ERenderViewResult::RendererResourcesUnavailable;
		SceneUniforms.Set(GPUSceneDynamicContext.GetGPUScene());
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
				SharedResources.FullscreenGeometry, ResolvedScene,
				Family.Options.bEnableWaterReflections))
				return ERenderViewResult::RendererResourcesUnavailable;
			if (Index == 0) Result.bPrimaryViewHasEnvironment = ResolvedScene.Receiver.Environment != nullptr;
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
					// An aborted launch can still own caster readers.
					auto& Gather = View.Logical.ShadowGather;
					if (!Gather.IsCompleted()) require(Gather.Wait());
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
		// Successful relevance and caster readers already depend on publication.
		if (Scene && Initialized != ERenderViewResult::Success) Scene->WaitForCacheMeshDrawCommandsTask();
		if (Initialized == ERenderViewResult::Success)
			Initialized = EndInitViews(Graph, Commands, Result, CullingResources, InstanceCullingManager);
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
		if (auto* Counts = RendererPrivate::GetMeshWorkCounts()) Counts->Report();
		// Finalize the family upload even when setup or graph authoring stopped early.
		if (!GPUSceneDynamicContext.RegisterGraphUse(Graph) && Result.Result == ERenderViewResult::Success)
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		if (Graph.GetState() == ERDGBuilderState::Recorded)
			FinishViews(Graph, Result);
		if (Result.Result != ERenderViewResult::Success)
		{
			Result.PerViewStatistics.clear();
			return Result;
		}
		if (bCountInvocation && !Result.PerViewStatistics.empty())
			Result.PerViewStatistics.front().Summary.DrawCalls = Commands.WaitAndGetNumRecordedDrawCommands() - DrawsBefore;
		return Result;
	}

	auto FSceneRenderer::FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result) -> void
	{
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			// Graph dispatch and GPUScene retirement need no CPU draw totals.
			// Publish this view only when its recording results are consumed.
			const auto& SceneResources = View.Resolved.Scene;
			if (const auto Base = SceneResources.Receiver.Observations.GBufferPass)
				Graph.WaitForPassRecording(Base);
			for (const auto& Shadow : SceneResources.DirectionalShadows)
				for (const auto& Cascade : Shadow.Cascades)
					if (Cascade.DepthPass) Graph.WaitForPassRecording(Cascade.DepthPass);
			if (Result.Result != ERenderViewResult::Success || View.SceneResult != ERenderViewResult::Success) continue;
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			View.Observation.Telemetry.Publish(*View.Logical.PreparedView, View, SortedLights, Statistics);
			if (Statistics && View.Observation.DrawCounter)
				Statistics->Summary.DrawCalls = View.Observation.DrawCounter->GetDrawCount();
		}
		if (Result.Result != ERenderViewResult::Success) return;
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
			const auto& Draws = Primary.Resolved.Scene.Receiver.Observations;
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
		ViewState = FSceneViewState::Resolve_RenderThread(ViewInfo.State, SharedResources);
		if (ViewState && !ViewState->TryBeginSubmission())
		{
			TemporalContext.OutputWidth = Output.GetSizeX();
			TemporalContext.OutputHeight = Output.GetSizeY();
			TemporalContext.RenderFrame =
				GRenderFrameCounterRenderThread;
			TemporalContext.Discontinuities =
				ESceneViewDiscontinuity::DuplicateSubmission;
			DURIN_WARN("Interleaved view submission ignored persistent history.");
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
		}
	}

	auto FSceneRenderer::PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult
	{
		auto& PreparedView = *ViewInfo.Logical.PreparedView;
		const auto& FeaturePlan = ViewInfo.PipelineState;
		auto& ResolvedSceneResources = ViewInfo.Resolved.Scene;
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
				ViewInfo, Scene,
				Output.GetFormat(), OutputLoad, ResolvedSceneResources.PostProcess))
				return ERenderViewResult::RendererResourcesUnavailable;
			const bool bDeferredSceneColor = FamilyPipelineState.UsesDeferredSceneColor();
			const FSceneTextureExtent OutputExtent{Output.GetSizeX(), Output.GetSizeY()};
			ResolvedSceneResources.ContactShadow = PrepareContactShadow_RenderThread(CommandList,
				SharedResources.FullscreenGeometry, ViewInfo, OutputExtent, FeaturePlan.ContactShadowRequest);
			ResolvedSceneResources.VolumetricCloudPasses = PrepareVolumetricCloudResources_RenderThread(CommandList,
				{.View = ViewInfo,
				 .Cloud = PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr,
				 .bHasCloudShadowLight = std::ranges::any_of(ViewInfo.AtmosphereLights, FViewInfo::CastsCloudShadow),
				 .Resolved = ResolvedSceneResources.VolumetricCloud ? &*ResolvedSceneResources.VolumetricCloud : nullptr,
				 .bAllowCompute = Family.Options.bAllowVolumetricCloudCompute,
				 .OutputExtent = OutputExtent, .bProductionDeferred = bDeferredSceneColor},
				SharedResources.VolumetricCloudRenderer, SharedResources.VolumetricCloudShadowRenderer);
			if (bDeferredSceneColor)
			{
				if (!DeferredLighting::PrepareResources(CommandList, SharedResources.FullscreenGeometry, SharedResources.DeferredLighting,
					ViewInfo.NumStandardDeferredLights() != 0))
					return ERenderViewResult::RendererResourcesUnavailable;
			}
			ResolvedSceneResources.AmbientOcclusion = PrepareAmbientOcclusion_RenderThread(CommandList,
				SharedResources.FullscreenGeometry, FeaturePlan.AmbientOcclusionRequest);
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
