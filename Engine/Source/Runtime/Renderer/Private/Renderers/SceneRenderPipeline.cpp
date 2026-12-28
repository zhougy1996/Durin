#include "Renderers/InstanceCulling.h"
#include "Renderers/InstanceCullingContext.h"
#include "GPUScene.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneViewState.h"
#include "Materials/MaterialRenderProxy.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"

#include "Renderers/SceneRendererProfiling.h"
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

namespace Durin
{
	struct FSceneRenderer::FInitViewTasks
	{
		std::vector<Tasks::TTask<bool>> ShadowGathers;

		~FInitViewTasks()
		{
			// An early return can leave caster readers borrowing scene and view storage.
			for (auto& Gather : ShadowGathers)
				if (!Gather.IsCompleted()) require(Gather.Wait());
		}
	};

	auto RendererPrivate::GetLastMeshWorkSample() -> const FMeshWorkSample*
	{
		check(IsInRenderingThread());
		const auto* Counts = GetMeshWorkCounts();
		return Counts ? &Counts->Last : nullptr;
	}

	auto FSceneRenderer::SetupMeshDrawCommands(FRDGBuilder& Graph, FViewInfo& ViewInfo, FInstanceCullingManager& Manager) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SetupMeshDrawCommands");
		auto& Telemetry = ViewInfo.Telemetry;
		using P = RendererPrivate::EMeshPipelinePass;
		const auto Buffer = SceneUniforms.GetBuffer(Graph);
		const auto Count = Buffer.operator->() ? Buffer->GPUSceneNumAllocatedInstances : 0;
		const bool ObserveVisibility = ViewInfo.MeshDrawCommandStats.CollectGPUVisibilityStats();
		// Only the phase's primary pass participates in deferred GPU batching.
		// Siblings still order and prepare their own direct streams independently.
		const auto Schedule = [&](FMeshDrawCommandPassSet& Draws, P Primary, const FSceneView& View,
			FInstanceCullingTelemetry& Stats, const std::optional<FViewFrustum>& Frustum = {}) {
			if (!Draws.GPUSceneView.MatchesSubmission(GPUSceneDynamicContext)) return false;
			if (Primary == P::GBuffer) Draws.Get(Primary); // Account for an empty GBuffer view.
			for (const auto& Entry : Draws.Entries)
			{
				if (!Entry) continue;
				const bool IsActivePrimary = Entry->GetPass() == Primary && (Primary == P::GBuffer || Entry->GetMaxNumDraws());
				auto Context = IsActivePrimary
					? FInstanceCullingContext(Primary, Manager, View, Family.Options, Stats, ObserveVisibility,
						Frustum ? &*Frustum : nullptr)
					: FInstanceCullingContext(Entry->GetPass());
				if (!Entry->DispatchInstanceSetup(Graph, GPUSceneDynamicContext, Family.Options.bEnableDynamicInstancing,
					Count, std::move(Context))) return false;
			}
			return true;
		};
		const auto ReceiverPass = FamilyPipelineState.GetReceiverPass();
		auto& Stats = ReceiverPass == P::Forward ? Telemetry.View.Forward : Telemetry.View.GBuffer;
		if (!Schedule(ViewInfo.MeshPasses, ReceiverPass, ViewInfo, Stats, ViewInfo.MainViewCulling.Frustum))
			return ERenderViewResult::RendererResourcesUnavailable;
		for (auto& Shadow : ViewInfo.DirectionalShadows)
		{
			if (!Shadow.HasAtlas()) continue;
			for (auto& Projection : Shadow.Cascades)
				if (!Schedule(Projection.Passes, P::ShadowDepth, Projection.CasterView, Telemetry.View.ShadowDepth))
					return ERenderViewResult::RendererResourcesUnavailable;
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
				View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Lit;
			}
			View.MainViewCulling = ResolveMainViewCullingPolicy(View);
		}
		if (!Scene) return true;
		// HZB eligibility shares packed flag bytes with frustum readers.
		for (auto& View : Views)
		{
			auto& History = View.Visibility.Occlusion;
			History.reset();
			auto* State = View.ViewState;
			if (!State) continue;
			if (!Family.Options.bEnableOcclusionHistory || !View.Settings.Mode.bEnableOcclusionCulling
				|| !View.MainViewCulling.Frustum)
			{
				State->HZBOcclusionTester.Invalidate();
				continue;
			}
			Scene->UpdatePrimitiveOcclusion_RenderThread();
			History = State->HZBOcclusionTester.BeginView(View, *Scene,
				Output.GetSizeX(), Output.GetSizeY(), GRenderFrameCounterRenderThread, FTime::Seconds());
		}
		Visibility.LaunchVisibilityTasks(*Scene, Views, Family.Options);
		const auto GatherSample = RendererSamples::LocalLightGather.Get();
		const auto Start = GatherSample ? FTime::Nanoseconds() : 0;
		if (!Visibility.FinishLightVisibility()) return false;
		SortedLights.GatherAndSortLights(Scene->GetLightSceneInfos(), Views);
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

	auto FSceneRenderer::BeginInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FInitViewTasks& InitTasks) -> ERenderViewResult
	{
		const auto Layout = InitFamilyLayout();
		if (Layout != ERenderViewResult::Success) return Layout;
		if (!Scene) return ERenderViewResult::RendererResourcesUnavailable;
		const auto Config = SharedResources.GetPreparationConfig_RenderThread(Scene->GetFeatureLevel());
		if (!Config.Version || (FamilyPipelineState.UsesDeferredSceneColor() ? !Config.Settings.bHybrid : !Config.Settings.bForward))
			return ERenderViewResult::RendererResourcesUnavailable;
		// A direct sky capture can publish scene updates itself. Finish it before
		// visibility and shadow tasks borrow packed scene arrays.
		if (Scene->EnvironmentLighting->WorldUpdateFrame != GRenderFrameCounterRenderThread)
			SharedResources.UpdateEnvironmentLighting_RenderThread(Commands, *Scene);
		auto Publication = Scene->UpdateAllPrimitiveSceneInfos(Graph, SharedResources);
		// Freeze view inputs before either visibility or a fitted caster view reads them.
		for (auto& ViewInfo : Views)
		{
			if (ViewInfo.Settings.Mode.RasterMode == ERasterMode::Wireframe && !Config.bSupportsWireframe)
				return ERenderViewResult::RendererResourcesUnavailable;
			ViewInfo.ViewState = FSceneViewState::Resolve_RenderThread(ViewInfo.State, SharedResources);
			if (ViewInfo.ViewState && !ViewInfo.ViewState->TryBeginSubmission())
			{
				DURIN_WARN("Interleaved view submission ignored persistent history.");
				ViewInfo.ViewState = nullptr;
			}
			ViewInfo.FeatureLevel = Config.FeatureLevel;
			if (!std::isfinite(ViewInfo.MaterialTimeSeconds)
				|| ViewInfo.MaterialTimeSeconds < 0.0)
				ViewInfo.MaterialTimeSeconds = FTime::Seconds() - GStartTime;
		}
		FVisibilityTaskData Visibility(Publication);
		if (!LaunchVisibilityAndPrepareLights(Visibility)) return ERenderViewResult::RendererResourcesUnavailable;
		InitTasks.ShadowGathers.reserve(Views.size());
		for (auto& View : Views) InitTasks.ShadowGathers.push_back(LaunchShadowGather(View, Publication));
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
			if (!Visibility.ProcessRenderThreadTasks(Index))
				return ERenderViewResult::RendererResourcesUnavailable;
			View.Visibility.Occlusion.reset();

			// A collection callback may change qualification policy for the next view.
			auto& Telemetry = View.Telemetry.View;
			const bool bObserveViewTelemetry = IsViewRenderTelemetryObserved();
			const bool bCapturePrimary = Family.bCaptureGraph && Index == 0;
			View.MeshDrawCommandStats = RendererPrivate::FMeshDrawCommandStatsManager({
				.bDrawStats = Statistics || bObserveViewTelemetry || bCapturePrimary,
				.bGPUVisibility = bCapturePrimary});
			Telemetry.VolumetricCloud.VolumetricCloudQuality =
				CanonicalizeVolumetricCloudQuality(View.Settings.VolumetricCloud.Quality);
			Telemetry.VolumetricCloud.VolumetricCloudDebugMode =
				CanonicalizeVolumetricCloudDebugMode(View.Settings.VolumetricCloud.DebugMode);
			Telemetry.Visibility = View.Visibility.Counts;
			if (View.Visibility.PendingTests)
				Telemetry.OcclusionHistoryHits = View.Visibility.PendingTests->HistoryHits;
		}
		Visibility.Finish();
		SharedResources.DirectionalShadowRenderer.Trim_RenderThread(Views);
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::EndInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
		FInstanceCullingManager& InstanceCullingManager, FInitViewTasks& InitTasks) -> ERenderViewResult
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
			if (!SharedResources.StaticMeshRenderer.BuildMeshPasses(*Scene, View, View.Visibility,
				GPUSceneDynamicContext, View.MeshPasses, ERenderPreparationMode::Full))
				return ERenderViewResult::RendererResourcesUnavailable;
		}
		// All receivers have dispatched setup. Join only the view being consumed.
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Gather = InitTasks.ShadowGathers[Index];
			if (!Gather.IsValid()) continue;
			if (!Gather.GetResult()) return ERenderViewResult::RendererResourcesUnavailable;
			for (auto& Shadow : View.DirectionalShadows)
			{
				for (auto& Projection : Shadow.Cascades)
				{
					const auto Start = FTime::Nanoseconds();
					auto Packets = std::move(Projection.Casters);
					FSceneVisibilityResult Selection;
					Selection.PersistentRevision = View.Visibility.PersistentRevision;
					Selection.CommandPackets.reserve(Packets.size());
					for (auto& Packet : Packets)
						if (!Packet.AppendToSelection(Projection.CasterView, Selection))
							return ERenderViewResult::RendererResourcesUnavailable;
					const auto& Bias = Projection.Bias;
					const bool Built = SharedResources.StaticMeshRenderer.BuildMeshPasses(*Scene, Projection.CasterView,
						Selection, GPUSceneDynamicContext, Projection.Passes, ERenderPreparationMode::ShadowDepth,
						std::array{Bias.RasterConstant, Bias.RasterSlope, Bias.RasterClamp});
					auto& Stats = View.Telemetry.View.DirectionalShadow;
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
		SkyLighting = SharedResources.EnvironmentLighting.GetSceneBinding_RenderThread(Scene);
		Reflections = Scene->EnvironmentLighting->Reflections.Published;
		for (auto& View : Views)
		{
			PrepareViewLighting(Commands, View);
			const auto DrawSetup = SetupMeshDrawCommands(Graph, View, InstanceCullingManager);
			if (DrawSetup != ERenderViewResult::Success) return DrawSetup;
			if (View.ViewState)
				View.CloudTemporal = View.ViewState->GetVolumetricCloudHistory().Begin(
					BuildSceneViewTemporalMetadata(View, Scene, Output.GetSizeX(), Output.GetSizeY()),
					GRenderFrameCounterRenderThread, View.bDiscardHistory);
		}
		Result.bPrimaryViewHasEnvironment = !Views.empty() && (SkyLighting || Reflections);

		return ERenderViewResult::Success;
	}

	FSceneRenderer::~FSceneRenderer()
	{
		// The family graph and its borrowed recordings have retired, including on early exits.
		for (auto& View : Views)
			if (View.ViewState) View.ViewState->EndSubmission();
	}

	auto FSceneRenderer::ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult
	{
		FSceneViewFamilyResult Result;
		if (Family.StatisticsScope == EViewStatisticsScope::AllViews) Result.PerViewStatistics.resize(Views.size());
		else if (Family.StatisticsScope == EViewStatisticsScope::PrimaryView) Result.PerViewStatistics.resize(1);
		const bool bCountInvocation = Views.size() == 1 && !Result.PerViewStatistics.empty();
		const uint64 DrawsBefore = bCountInvocation ? Commands.WaitAndGetNumRecordedDrawCommands() : 0;
		FRDGBuilder Graph;
		if (Family.bCaptureGraph) Graph.BeginCapture();
		if (Views.size() > 1)
			for (size_t Index = 0; Index < Result.PerViewStatistics.size(); ++Index)
				Views[Index].DrawCounter = Graph.AllocObject<FRHIDrawCounter>();
		auto& CullingResources = *Graph.AllocObject<FInstanceCullingResources>();
		auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(Graph, SceneUniforms, CullingResources);
		const auto InitViewsTimingSink = RendererSamples::SceneInitViews.Get();
		const auto InitViewsStart = InitViewsTimingSink ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
		{
			FInitViewTasks InitTasks;
			Result.Result = BeginInitViews(Graph, Commands, Result, InitTasks);
			if (Result.Result == ERenderViewResult::Success)
				Result.Result = EndInitViews(Graph, Commands, Result, InstanceCullingManager, InitTasks);
			else if (Scene)
				Scene->WaitForCacheMeshDrawCommandsTask();
		}
		if (InitViewsTimingSink)
			InitViewsTimingSink(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - InitViewsStart).count());
		if (Result.Result == ERenderViewResult::Success)
		{
			if (Render(Graph, Commands, InstanceCullingManager))
			{
				auto Capture = Family.bCaptureGraph ? std::make_shared<FRDGCapture>() : nullptr;
				ExecuteGraph_RenderThread(Graph, Commands, Capture.get());
				Result.GraphCapture = std::move(Capture);
			}
			else Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		}
		if (auto* Counts = RendererPrivate::GetMeshWorkCounts()) Counts->Report();
		// Finalize the family upload even when setup or graph authoring stopped early.
		if (!GPUSceneDynamicContext.RegisterGraphUse(Graph) && Result.Result == ERenderViewResult::Success)
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		if (Result.Result == ERenderViewResult::Success) FinishViews(Result);
		if (Result.Result != ERenderViewResult::Success)
		{
			Result.PerViewStatistics.clear();
			return Result;
		}
		if (bCountInvocation && !Result.PerViewStatistics.empty())
			Result.PerViewStatistics.front().Summary.DrawCalls = Commands.WaitAndGetNumRecordedDrawCommands() - DrawsBefore;
		return Result;
	}

	auto FSceneRenderer::FinishViews(FSceneViewFamilyResult& Result) -> void
	{
		const auto& Primary = Views.front();
		if (Primary.SceneResult != ERenderViewResult::Success)
		{
			if (std::ranges::none_of(Views, [](const auto& View) { return View.SceneResult == ERenderViewResult::Success; }))
			{
				Result.Result = Primary.SceneResult;
				return;
			}
			if (Family.StatisticsScope == EViewStatisticsScope::PrimaryView) Result.PerViewStatistics.clear();
		}
		if (!Result.PerViewStatistics.empty() || IsViewRenderTelemetryObserved())
		{
			for (size_t Index = 0; Index < Views.size(); ++Index)
			{
				auto& View = Views[Index];
				if (View.SceneResult != ERenderViewResult::Success) continue;
				auto* Statistics = Index < Result.PerViewStatistics.size() ? &Result.PerViewStatistics[Index] : nullptr;
				View.Telemetry.Publish(View, SortedLights, Statistics);
				if (Statistics && View.DrawCounter)
					Statistics->Summary.DrawCalls = View.DrawCounter->GetDrawCount();
			}
		}
		if (Result.GraphCapture && Primary.SceneResult == ERenderViewResult::Success)
		{
			const auto& Draws = Primary.MeshPasses.Observations;
			Result.InstanceCulling.LocalDirectDraws = Draws.GBufferLocalDirectSubmissions;
			Result.InstanceCulling.IndirectDraws = Draws.IndirectSubmissions;
			if (auto Query = Primary.Telemetry.View.GBuffer.GPUCullingVisibility)
				Result.InstanceCulling.PollVisibility = [Query](FGPUCullingVisibilityCounts& Counts) {
					const auto State = Query->GetState();
					if (State == ERHIGPUReadbackState::Ready) Counts = Query->GetCounts().value();
					return State;
				};
		}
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
