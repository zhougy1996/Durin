#include "Renderers/InstanceCulling.h"
#include "Renderers/InstanceCullingContext.h"
#include "GPUScene.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneViewState.h"
#include "Materials/MaterialRenderProxy.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/ViewInfo.h"
#include "ViewRenderStatistics.h"
#include "Renderers/MeshPassProcessor.h"

#include "Profiling/Profiling.h"
#include "RHICommandList.h"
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

	auto FSceneRenderer::SetupMeshDrawCommands(FRDGBuilder& Graph, FViewInfo& ViewInfo, FInstanceCullingManager& Manager) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.SetupMeshDrawCommands");
		using P = RendererPrivate::EMeshPipelinePass;
		const auto Buffer = SceneUniforms.GetBuffer(Graph);
		const auto Count = Buffer.operator->() ? Buffer->GPUSceneNumAllocatedInstances : 0;
		// Only the phase's primary pass participates in deferred GPU batching.
		// Siblings still order and prepare their own direct streams independently.
		const auto Schedule = [&](FMeshDrawCommandPassSet& Draws, P Primary, const FSceneView& View,
			const std::optional<FViewFrustum>& Frustum = {}) {
			if (!Draws.GPUSceneView.MatchesSubmission(GPUSceneDynamicContext)) return false;
			if (Primary == P::GBuffer) Draws.Get(Primary); // Account for an empty GBuffer view.
			for (const auto& Entry : Draws.Entries)
			{
				if (!Entry) continue;
				const bool IsActivePrimary = Entry->GetPass() == Primary && (Primary == P::GBuffer || Entry->GetMaxNumDraws());
				auto Context = IsActivePrimary
					? FInstanceCullingContext(Primary, Manager, View, Family.Options,
						Frustum ? &*Frustum : nullptr)
					: FInstanceCullingContext(Entry->GetPass());
				if (!Entry->DispatchInstanceSetup(Graph, GPUSceneDynamicContext, Family.Options.bEnableDynamicInstancing,
					Count, std::move(Context))) return false;
			}
			return true;
		};
		const auto ReceiverPass = FamilyPipelineState.GetReceiverPass();
		if (!Schedule(ViewInfo.MeshPasses, ReceiverPass, ViewInfo, ViewInfo.MainViewCulling.Frustum))
			return ERenderViewResult::RendererResourcesUnavailable;
		for (auto& Shadow : ViewInfo.DirectionalShadows)
		{
			if (!Shadow.HasAtlas()) continue;
			for (auto& Projection : Shadow.Cascades)
				if (!Schedule(Projection.Passes, P::ShadowDepth, Projection.CasterView))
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
		if (!Visibility.FinishLightVisibility()) return false;
		SortedLights.GatherAndSortLights(Scene->GetLightSceneInfos(), Views);
		for (auto& View : Views)
		{
			View.UpdateLocalLightCounts(SortedLights);
			View.SelectDirectionalLights(SortedLights);
		}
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

	auto FSceneRenderer::BeginInitViews(FRHICommandListImmediate& Commands,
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
		auto Publication = Scene->UpdateAllPrimitiveSceneInfos(SharedResources);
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
			if (!Visibility.ProcessRenderThreadTasks(Index))
				return ERenderViewResult::RendererResourcesUnavailable;
			View.Visibility.Occlusion.reset();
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
					if (!Built) return ERenderViewResult::RendererResourcesUnavailable;
					if (Index == 0 && Result.PrimaryViewStatistics)
						Result.PrimaryViewStatistics->Shadow.Triangles += Selection.StaticMesh.Triangles + Selection.SplineMesh.Triangles;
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

	void FViewInfo::FinishOcclusion(ERenderViewResult FamilyResult)
	{
		auto Pending = std::move(PendingOcclusion);
		if (!Pending || FamilyResult != ERenderViewResult::Success || SceneResult != ERenderViewResult::Success) return;
		const auto* BasePass = MeshPasses.Find(RendererPrivate::EMeshPipelinePass::GBuffer);
		if (BasePass && BasePass->GetDrawStatus() == RendererPrivate::EMeshDrawStatus::Complete)
			ViewState->HZBOcclusionTester.Publish(Pending);
	}

	auto FSceneRenderer::ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult
	{
		FSceneViewFamilyResult Result;
		if (Family.bCollectPrimaryViewStatistics) Result.PrimaryViewStatistics.emplace();
		FRDGBuilder Graph;
		if (Family.bCaptureGraph) Graph.BeginCapture();
		auto& CullingResources = *Graph.AllocObject<FInstanceCullingResources>();
		auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(Graph, SceneUniforms, CullingResources);
		{
			FInitViewTasks InitTasks;
			Result.Result = BeginInitViews(Commands, InitTasks);
			if (Result.Result == ERenderViewResult::Success)
				Result.Result = EndInitViews(Graph, Commands, Result, InstanceCullingManager, InitTasks);
			else if (Scene)
				Scene->WaitForCacheMeshDrawCommandsTask();
		}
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
		// Skipped passes can still borrow the submission and graph-owned culling data.
		for (const auto& View : Views)
		{
			View.MeshPasses.WaitForPendingSetupTasks();
			for (const auto& Shadow : View.DirectionalShadows)
				for (const auto& Projection : Shadow.Cascades)
					Projection.Passes.WaitForPendingSetupTasks();
		}
		if (!GPUSceneDynamicContext.RegisterGraphUse(Graph) && Result.Result == ERenderViewResult::Success)
			Result.Result = ERenderViewResult::RendererResourcesUnavailable;
		for (auto& View : Views)
		{
			View.FinishOcclusion(Result.Result);
			if (Result.Result != ERenderViewResult::Success) continue;
			View.CloudPasses.Finish(Graph, SharedResources.RDGAllocator,
				View.ViewState ? &View.ViewState->GetVolumetricCloudHistory() : nullptr);
			for (const auto& [Pass, Route] : View.ContactPasses)
				if (!Graph.IsPassCulled(Pass)) View.ContactShadowRoute = Route;
		}
		if (Result.Result == ERenderViewResult::Success) FinishViews(Result);
		else Result.PrimaryViewStatistics.reset();
		return Result;
	}

	static void FinishSceneViewStatistics(const FViewInfo& RenderView,
		const FSortedLightSetSceneInfo& SortedLightSet, FSceneViewStatistics& Result)
	{
		Result.Visibility = RenderView.Visibility.Counts;
		Result.StaticMesh = RenderView.Visibility.StaticMesh;
		Result.SplineMesh = RenderView.Visibility.SplineMesh;
		for (const auto& Shadow : RenderView.DirectionalShadows)
		{
			++Result.Shadow.ShadowedLights;
			Result.Shadow.Projections += Shadow.NumCascades();
			if (Shadow.Light == RenderView.GetMainDirectionalLight())
				Result.Shadow.MainLightCascades = Shadow.NumCascades();
		}
		Result.Lights.Directional = static_cast<uint32>(RenderView.VisibleDirectionalLights.size());
		for (const auto& Light : RenderView.GetVisibleLocalLights(SortedLightSet))
		{
			if (Light.SortKey == FSortedLightSceneInfo::ESortKey::Point) ++Result.Lights.Point;
			else ++Result.Lights.Spot;
		}
		Result.Shadow.bEnabled = Result.Shadow.Projections != 0;
		Result.Shadow.ContactRoute = RenderView.ContactShadowRoute;
		Result.Shadow.bContactEnabled = Result.Shadow.ContactRoute != EContactShadowExecutionRoute::None;
		Result.VolumetricCloud = RenderView.CloudPasses.Statistics;
		Result.VolumetricCloud.Quality = CanonicalizeVolumetricCloudQuality(RenderView.Settings.VolumetricCloud.Quality);
		Result.VolumetricCloud.DebugMode = CanonicalizeVolumetricCloudDebugMode(RenderView.Settings.VolumetricCloud.DebugMode);
	}

	auto FSceneRenderer::FinishViews(FSceneViewFamilyResult& Result) -> void
	{
		const auto& Primary = Views.front();
		if (Primary.SceneResult != ERenderViewResult::Success)
		{
			Result.PrimaryViewStatistics.reset();
			if (std::ranges::none_of(Views, [](const auto& View) { return View.SceneResult == ERenderViewResult::Success; }))
				Result.Result = Primary.SceneResult;
		}
		else if (Result.PrimaryViewStatistics)
			FinishSceneViewStatistics(Primary, SortedLights, *Result.PrimaryViewStatistics);
	}

	auto FSceneRenderer::ExecuteGraph_RenderThread(
		FRDGBuilder& Graph,
		FRHICommandListImmediate& CommandList,
		FRDGCapture* OutRenderGraphCapture
	) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ExecuteGraph");
		Graph.Execute(CommandList, &SharedResources.RDGAllocator);
		if (CommandList.IsRHIThreadEnabled() && CommandList.CanDispatchToRHIThread())
			CommandList.DispatchToRHIThread();
		if (OutRenderGraphCapture) *OutRenderGraphCapture = Graph.Capture();
	}
} // namespace Durin
