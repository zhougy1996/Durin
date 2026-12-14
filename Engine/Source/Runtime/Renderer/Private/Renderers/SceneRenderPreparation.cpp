#include "Renderers/SceneRenderer.h"
#include "DynamicRHI.h"
#include "Renderers/ShadowMapLayout.h"
#include "RHITextureReference.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/RenderStageTimings.h"
#include "Renderers/GPUSceneRendering.h"
#include "GPUScene.h"
#include "Renderers/StaticMeshSectionResources.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneViewPreparation.h"

#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "Asset/Asset.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Scene.h"
#include "Renderers/MeshPassProcessor.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Math/Operations.h"
#include "Misc/Time.h"
#include "CoreGlobals.h"

namespace Durin
{
	auto BuildSceneViewRequirements(const FSceneView& View, const FSceneViewRenderOptions& Options) -> FSceneViewRequirements
	{
		FSceneViewRequirements Result;
		Result.MainViewCulling = ResolveMainViewCullingPolicy(View);
		const bool bLit = View.Settings.Mode.RenderMode == ERenderMode::Lit;
		Result.bIsolatedDeferred = Options.DeferredDirectionalDebugMode != EDeferredDirectionalDebugMode::Disabled
			|| Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled;

		const auto DeferredOutput = Options.DeferredDirectionalDebugMode;
		const bool bLocalOutput = DeferredOutput == EDeferredDirectionalDebugMode::Local
			|| DeferredOutput == EDeferredDirectionalDebugMode::Final;
		Result.bEvaluateDeferredLocalLights = GetSceneColorRoute(View.Settings.Mode) == ESceneColorRoute::Deferred
			|| (bLocalOutput && Options.GroundTruthAmbientOcclusionDebugMode == EGroundTruthAmbientOcclusionDebugMode::Disabled);

		Result.bSelectLocalLights = bLit || Result.bEvaluateDeferredLocalLights;

		const auto Diagnostic = View.Settings.DirectionalShadow.DiagnosticMode;
		Result.bDirectionalShadow = bLit || Result.bIsolatedDeferred
			|| (Diagnostic > EDirectionalShadowDiagnosticMode::Lit && Diagnostic < EDirectionalShadowDiagnosticMode::Count);
		return Result;
	}

	auto FSceneRenderer::PrepareView_RenderThread(
		FRHICommandListImmediate& CommandList,
		FViewInfo& ViewInfo, FSceneViewState* DrawViewState
	) -> std::expected<FSceneRenderPlan, ERenderViewResult>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareView");
		const FSceneViewRenderOptions& Options = Family.Options;
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		FSceneRenderPlan PreparedView;
		if (!Scene) return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
		PreparedView.PreparationConfig = SharedResources.GetPreparationConfig_RenderThread(Scene->GetFeatureLevel());
		if (!PreparedView.PreparationConfig.Version
			|| (ViewInfo.Settings.Mode.RasterMode == ERasterMode::Wireframe
				&& !PreparedView.PreparationConfig.bSupportsWireframe))
			return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
		ViewInfo.FeatureLevel = PreparedView.PreparationConfig.FeatureLevel;
		if (!std::isfinite(ViewInfo.MaterialTimeSeconds)
			|| ViewInfo.MaterialTimeSeconds < 0.0)
			ViewInfo.MaterialTimeSeconds = FTime::Seconds() - GStartTime;
		FStaticMeshPreparationCache MeshPreparationCache;
		MeshPreparationCache.bAllowInstanceRanges = FamilyPipelineState.UsesDeferredSceneColor()
			&& Options.bEnableGPUCulling && Options.bEnableDynamicInstancing;
		auto* DrawLists = Scene->FindCachedMeshDrawCommands();
		if (!DrawLists) return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
		auto& Cache = DrawLists->MeshPreparation;
		Cache.BeginSubmission();
		struct FEndCommandSubmission
		{
			FMeshDrawDescriptionCache& Cache;
			~FEndCommandSubmission() { Cache.EndSubmission(); }
		} EndCommandSubmission{Cache};
		MeshPreparationCache.Commands = &Cache;
		std::optional<FStaticMeshPreparationWork> ReceiverWork;
		if (Scene != nullptr)
		{
			FSceneVisibilityResult& Visibility = VisibilityScratch;
			PrepareSceneVisibility(
				*Scene, ViewInfo.Logical.Requirements.MainViewCulling, Visibility
			);
			Telemetry.View.Visibility = {
				.SubmittedPrimitives = Visibility.Counts.SubmittedPrimitives,
				.HiddenPrimitives = Visibility.Counts.HiddenPrimitives,
				.FrustumCulledPrimitives = Visibility.Counts.FrustumCulledPrimitives,
				.VisiblePrimitives = Visibility.SceneInfos.size(),
				.InvalidBoundsFallbacks = Visibility.Counts.InvalidBoundsFallbacks,
				.InvalidViewFallbacks = Visibility.Counts.InvalidViewFallbacks
			};
			if (DrawViewState)
			{
				if (ViewInfo.Settings.Mode.bEnableOcclusionCulling && Options.bEnableOcclusionHistory
					&& !DrawViewState->GetVolumetricCloudHistory().IsSubmissionActive()
					&& ViewInfo.Logical.Requirements.MainViewCulling.Frustum)
				{
					const auto Before = Visibility.SceneInfos.size();
					Scene->UpdatePrimitiveOcclusion_RenderThread();
					PreparedView.OcclusionFeedback = DrawViewState->HZBOcclusionTester.Prepare(CommandList, ViewInfo, *Scene,
						SharedResources.Coordinator.GetGeneration_RenderThread(), Output.GetSizeX(), Output.GetSizeY(),
						GRenderFrameCounterRenderThread, FTime::Seconds(), Visibility.SceneInfos);
					Telemetry.View.Visibility.OcclusionCulledPrimitives = Before - Visibility.SceneInfos.size();
				}
				else DrawViewState->HZBOcclusionTester.Invalidate();
			}
			PreparedView.Receiver.CullingFrustum = ViewInfo.Logical.Requirements.MainViewCulling.Frustum;
			ReceiverWork.emplace(BeginStaticMeshView_RenderThread(CommandList, Visibility.SceneInfos, ViewInfo,
				ViewInfo.Settings.Mode.RasterMode, ERenderPreparationMode::Full, &MeshPreparationCache));
			Visibility.SceneInfos.clear();
			auto PrepareShadow = [&](const FDirectionalLightSceneProxy& Selected, bool bMainLight)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareDirectionalShadows");
				++Telemetry.View.DirectionalShadow.ShadowSelectedLights;
				const auto ShadowPreparationStart =
					std::chrono::steady_clock::now();
				auto& Shadow = PreparedView.DirectionalShadows.emplace_back();
				Shadow.Light = &Selected;
				Shadow.bMainLight = bMainLight;
				const auto* Caps = GDynamicRHI->RHIGetCapabilities();
				if (Caps && TryPrepareDirectionalShadowView(ViewInfo, Selected.GetDesc().Id, Selected.GetData(),
					Shadow.View, FDirectionalShadowMapLayout::MaxProjectionSize(
						Caps->MaxTextureDimension2D, ViewInfo.Settings.DirectionalShadow.Candidate)))
				{
					if (!bMainLight) Shadow.View.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
					++Telemetry.View.DirectionalShadow.ShadowValidReceiverViews;
					const size_t DiagnosticIndex = static_cast<size_t>(
						Shadow.View.DiagnosticMode
					);
					if (DiagnosticIndex
						< Telemetry.View.DirectionalShadow.ShadowDiagnosticViews.size())
						++Telemetry.View.DirectionalShadow.ShadowDiagnosticViews[DiagnosticIndex];
					Telemetry.View.DirectionalShadow.ShadowCandidate =
						Shadow.View.Candidate;
					Telemetry.View.DirectionalShadow.ShadowCascadeCount =
						Shadow.View.CascadeCount;
					const FDirectionalShadowFilter& Filter =
						Shadow.View.Cascades[0].Filter;
					const size_t QualityIndex = static_cast<size_t>(Filter.Quality);
					if (QualityIndex < Telemetry.View.DirectionalShadow.ShadowQualityViews.size())
						++Telemetry.View.DirectionalShadow.ShadowQualityViews[QualityIndex];
					Telemetry.View.DirectionalShadow.ShadowComparisonOperations +=
						Filter.ComparisonOperations;
					Telemetry.View.DirectionalShadow.ShadowTransitionComparisonOperations +=
						Shadow.View.CascadeCount > 1 ? 2u * Filter.ComparisonOperations : Filter.ComparisonOperations;
					Telemetry.View.DirectionalShadow.ShadowGuardTexels +=
						Filter.GuardTexels;
					Telemetry.View.DirectionalShadow.ShadowInvalidQualityFallbacks +=
						Filter.bUsedInvalidQualityFallback ? 1u : 0u;
					const auto DiscoveryStart = std::chrono::steady_clock::now();
					const auto CasterTable =
						PrepareDirectionalShadowCasterTable(
							*Scene, Shadow.View.GetProjections()
						);
					Telemetry.View.DirectionalShadow.ShadowDiscoveryMembershipNanoseconds +=
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now() - DiscoveryStart
						)
												.count());
					auto& CascadeWork = ViewInfo.Logical.PendingShadowCascades;
					CascadeWork.reserve(CascadeWork.size() + Shadow.View.CascadeCount);
					for (uint32 CascadeIndex = 0;
						CascadeIndex < Shadow.View.CascadeCount; ++CascadeIndex)
					{
						const auto Start = std::chrono::steady_clock::now();
						CascadeWork.push_back(BeginStaticMeshView_RenderThread(CommandList, CasterTable.Cascades[CascadeIndex].SceneInfos,
							Shadow.View.Cascades[CascadeIndex].CasterView,
							ERasterMode::Solid, ERenderPreparationMode::ShadowDepth, &MeshPreparationCache));
						Telemetry.View.DirectionalShadow.ShadowStaticSplinePreparationNanoseconds +=
							static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
								std::chrono::steady_clock::now() - Start).count());
					}
					Telemetry.View.DirectionalShadow.ShadowSceneTraversals +=
						CasterTable.SceneTraversals;
					Telemetry.View.DirectionalShadow.ShadowUniqueSubmittedCasters +=
						CasterTable.UniqueSubmitted;
					Telemetry.View.DirectionalShadow.ShadowUniqueHiddenCasters +=
						CasterTable.UniqueHidden;
					Telemetry.View.DirectionalShadow.ShadowUniqueEligibleStaticMeshCasters +=
						CasterTable.UniqueEligibleStaticMeshes;
					Telemetry.View.DirectionalShadow.ShadowUniqueEligibleSplineMeshCasters +=
						CasterTable.UniqueEligibleSplineMeshes;
					Telemetry.View.DirectionalShadow.ShadowCascadeClassificationTests +=
						CasterTable.CascadeClassificationTests;
					Telemetry.View.DirectionalShadow.ShadowMembershipPopcount +=
						CasterTable.MembershipPopcount;
					for (uint32 CascadeIndex = 0;
						 CascadeIndex < Shadow.View.CascadeCount;
						 ++CascadeIndex)
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareShadowCascade");
						const auto& Cascade =
							Shadow.View.Cascades[CascadeIndex];
						auto& CascadeTelemetry =
							Telemetry.View.DirectionalShadow.ShadowCascades[CascadeIndex];
						// Report the first shadow's projection and aggregate caster counts across all lights.
						if (PreparedView.DirectionalShadows.size() == 1)
						{
							CascadeTelemetry.NearDepth = Cascade.NearDepth;
							CascadeTelemetry.FarDepth = Cascade.FarDepth;
							CascadeTelemetry.TransitionStartDepth =
								Cascade.TransitionStartDepth;
							CascadeTelemetry.TexelWorldSizeX = Cascade.TexelWorldSize.x;
							CascadeTelemetry.TexelWorldSizeY = Cascade.TexelWorldSize.y;
							CascadeTelemetry.ComparisonOperations =
								Cascade.Filter.ComparisonOperations;
							CascadeTelemetry.GuardTexels = Cascade.Filter.GuardTexels;
						}
						Telemetry.View.DirectionalShadow.ShadowBiasFallbacks +=
							Cascade.Bias.bUsedFallback ? 1u : 0u;
						Telemetry.View.DirectionalShadow.ShadowBiasClamps +=
							Cascade.Bias.bTotalClamped ? 1u : 0u;
						const FDirectionalShadowCasterCandidates& Casters =
							CasterTable.Cascades[CascadeIndex];
						CascadeTelemetry.SubmittedCasters += Casters.Submitted;
						CascadeTelemetry.HiddenCasters += Casters.Hidden;
						CascadeTelemetry.CulledCasters += Casters.Culled;
						CascadeTelemetry.InvalidBoundsFallbacks +=
							Casters.InvalidBoundsFallbacks;
						Telemetry.View.DirectionalShadow.ShadowSubmittedCasters += Casters.Submitted;
						Telemetry.View.DirectionalShadow.ShadowHiddenCasters += Casters.Hidden;
						Telemetry.View.DirectionalShadow.ShadowCulledCasters += Casters.Culled;
						Telemetry.View.DirectionalShadow.ShadowInvalidBoundsFallbacks +=
							Casters.InvalidBoundsFallbacks;
					}
					Telemetry.View.DirectionalShadow.ShadowLogicalPreparationNanoseconds +=
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now()
												- ShadowPreparationStart
						)
												.count());
				}
				else if (Selected.GetData().bCastShadows)
				{
					++Telemetry.View.DirectionalShadow.ShadowInvalidReceiverViews;
					Telemetry.View.DirectionalShadow.ShadowLogicalPreparationNanoseconds +=
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now()
												- ShadowPreparationStart
						)
												.count());
					PreparedView.DirectionalShadows.pop_back();
				}
				else
				{
					PreparedView.DirectionalShadows.pop_back();
				}
			};
			if (ViewInfo.Logical.Requirements.bDirectionalShadow && ViewInfo.GetMainDirectionalLight())
			{
				PreparedView.DirectionalShadows.reserve(ViewInfo.VisibleDirectionalLights.size());
				PrepareShadow(*ViewInfo.GetMainDirectionalLight(), true);
				const auto Mode = Options.DeferredDirectionalDebugMode;
				const bool bDeferred = FamilyPipelineState.UsesDeferredSceneColor()
					|| Mode == EDeferredDirectionalDebugMode::Directional || Mode == EDeferredDirectionalDebugMode::Final;
				if (bDeferred && (!PreparedView.GetMainShadow()
					|| ViewInfo.Settings.DirectionalShadow.DiagnosticMode == EDirectionalShadowDiagnosticMode::Lit))
				{
					for (const auto* Light : ViewInfo.VisibleDirectionalLights)
						if (Light != ViewInfo.GetMainDirectionalLight() && Light->GetData().bCastShadows)
							PrepareShadow(*Light, false);
				}
			}
		}
		if (Scene != nullptr)
		{
			FVolumetricCloudSceneSnapshot Cloud;
			if (Scene->GetActiveVolumetricCloud_RenderThread(Cloud))
			{
				PreparedView.VolumetricCloud.emplace();
				PreparedView.VolumetricCloud->HistoryKey = Cloud.Desc.HistoryKey;
				PreparedView.VolumetricCloud->HistoryKey ^=
					CalculateVolumetricCloudLightingKey(ViewInfo.GetMainDirectionalLight());
				PreparedView.VolumetricCloud->Parameters =
					BuildVolumetricCloudParameters(
						Cloud.Desc.Data, ViewInfo.GetMainDirectionalLight());
				auto ResolveDimension = [](const FRHITextureReferenceRef& Reference,
										   ETextureDimension Dimension) -> FRHITexture* {
					FRHITexture* Texture = Reference != nullptr ? Reference->GetReferencedTexture_RenderThread() : nullptr;
					return Texture != nullptr && Texture->GetDimension() == Dimension ? Texture : nullptr;
				};
				PreparedView.VolumetricCloud->Textures.BaseDensity = ResolveDimension(
					Cloud.Desc.Data.BaseDensityTexture, ETextureDimension::Texture3D
				);
				PreparedView.VolumetricCloud->Textures.DetailDensity = ResolveDimension(
					Cloud.Desc.Data.DetailDensityTexture, ETextureDimension::Texture3D
				);
				PreparedView.VolumetricCloud->Textures.Weather = ResolveDimension(
					Cloud.Desc.Data.WeatherTexture, ETextureDimension::Texture2D
				);
			}
		}
		if (ReceiverWork) PreparedView.Receiver.StaticMeshes = FinishStaticMeshView(std::move(*ReceiverWork));
		Telemetry.View.CombinedTranslucentGeometryDraws = PreparedView.Receiver.StaticMeshes.Translucent.size();
		return PreparedView;
	}

	auto FSceneRenderer::FinishShadowCascade(FViewInfo& ViewInfo, FPreparedDirectionalShadow& Shadow, uint32 Index, size_t WorkIndex) -> void
	{
		auto& Telemetry = ViewInfo.Observation.Telemetry.View.DirectionalShadow;
		const auto Start = FTime::Nanoseconds();
		auto& Meshes = Shadow.StaticMeshes[Index];
		Meshes = FinishStaticMeshView(std::move(ViewInfo.Logical.PendingShadowCascades[WorkIndex]));
		Telemetry.ShadowStaticSplinePreparationNanoseconds += FTime::Nanoseconds() - Start;

		const auto& Bias = Shadow.View.Cascades[Index].Bias;
		for (auto* Bucket : {&Meshes.Opaque, &Meshes.Masked})
			for (auto& Draw : *Bucket)
				Draw.RasterBias = {Bias.RasterConstant, Bias.RasterSlope, Bias.RasterClamp};

		Telemetry.ShadowStaticSplinePrimitiveFactBuilds += Meshes.SharedPrimitiveFactBuilds;
		Telemetry.ShadowSelectedLODFactBuilds += Meshes.SelectedLODFactBuilds;
		Telemetry.ShadowStaticSplineSectionFactBuilds += Meshes.SharedSectionFactBuilds;
		auto& Cascade = Telemetry.ShadowCascades[Index];
		Cascade.PreparedStaticMeshCasters += Meshes.PreparedLocalPrimitives;
		Cascade.PreparedSplineMeshCasters += Meshes.PreparedSplinePrimitives;
		Cascade.PreparedTriangles += Meshes.SelectedTriangles;
		Telemetry.ShadowPreparedStaticMeshCasters += Meshes.PreparedLocalPrimitives;
		Telemetry.ShadowPreparedSplineMeshCasters += Meshes.PreparedSplinePrimitives;
		Telemetry.ShadowPreparedTriangles += Meshes.SelectedTriangles;
		Telemetry.ShadowLogicalPreparationNanoseconds += FTime::Nanoseconds() - Start;
	}

	auto FSceneRenderer::CollectViewGPUScene(FViewInfo& ViewInfo) -> ERenderViewResult
	{
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		auto Dynamic = std::make_shared<FGPUSceneDynamicContext>(Scene ? Scene->GPUScene : nullptr);
		ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives = CollectGPUScenePrimitives(PreparedView.Receiver.StaticMeshes, Dynamic);
		if (ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives.size() != PreparedView.Receiver.StaticMeshes.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
		ResolvedSceneResources.Receiver.StaticMeshes.GPUSceneDynamicContext = Dynamic;
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = PreparedView.DirectionalShadows[I];
			for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
			{
				const auto& Prepared = Shadow.StaticMeshes[Cascade];
				auto& Resolved = ResolvedSceneResources.DirectionalShadows[I].StaticMeshes[Cascade];
				Resolved.GPUScenePrimitives = CollectGPUScenePrimitives(Prepared, Dynamic);
				if (Resolved.GPUScenePrimitives.size() != Prepared.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
				Resolved.GPUSceneDynamicContext = Dynamic;
			}
		}
		ViewInfo.Resolved.GPUSceneDynamicContext = std::move(Dynamic);

		return ERenderViewResult::Success;
	}

	struct FLocalLightReceivers
	{
		bool bForward = false;
		bool bDeferred = false;
	};

	static auto FindLocalLightReceivers(const FViewInfo& View, const FPreparedStaticMeshView& Meshes) -> FLocalLightReceivers
	{
		const auto IsLit = [](const FPreparedStaticMeshDraw& Draw) {
			const auto& Material = Draw.Command->Material.PlanningPassIdentity;
			return !Material.bIsSky && Material.ShaderMap.ShadingModel != EMaterialShadingModel::Unlit;
		};
		const auto WritesLitGBuffer = [&](const FPreparedStaticMeshDraw& Draw) {
			return IsLit(Draw) && Draw.Command->bSupportsGBuffer &&
				Draw.Command->Material.PlanningPassIdentity.ShaderMap.ShadingModel != EMaterialShadingModel::SingleLayerWater;
		};
		const bool bForwardOpaque = GetSceneColorRoute(View.Settings.Mode) == ESceneColorRoute::Forward;
		return {
			View.Settings.Mode.RenderMode == ERenderMode::Lit && (std::ranges::any_of(Meshes.Translucent, IsLit)
				|| (bForwardOpaque && (std::ranges::any_of(Meshes.Opaque, IsLit) || std::ranges::any_of(Meshes.Masked, IsLit)))),
			View.Logical.Requirements.bEvaluateDeferredLocalLights &&
				(std::ranges::any_of(Meshes.Opaque, WritesLitGBuffer) || std::ranges::any_of(Meshes.Masked, WritesLitGBuffer))
		};
	}

	auto FSceneRenderer::ResolveSceneRenderResources_RenderThread(
		FRHICommandListImmediate& CommandList,
		FViewInfo& ViewInfo, FViewResourcePreparation& Demand, bool bPrepareOnly
	) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ResolveSceneResources");
		RendererPrivate::FRenderStageTimings Timings(bPrepareOnly, "ResolveSceneResources");
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		Timings.Next("StaticMeshResources");
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const FSceneView& View = ViewInfo;
		const auto& ReceiverMeshes = PreparedView.Receiver.StaticMeshes;
		if (ReceiverMeshes.bPreparationFailed) return ERenderViewResult::RendererResourcesUnavailable;
		ResolvedSceneResources.Receiver.StaticMeshes.Environment = SharedResources.EnvironmentLighting.GetSceneBinding_RenderThread(Scene);
		FStaticMeshSectionResourceContext SectionResources;
		{
			FViewResourcePreparation::FBatch GeometryBatch(Demand);
			if (ReceiverMeshes.HasResourceFailure()) Demand.Fail();
			const FGeometryResolutionResult GeometryResolution =
				SharedResources.StaticMeshRenderer.PrepareResources_RenderThread(CommandList, ReceiverMeshes,
					ResolvedSceneResources.Receiver.StaticMeshes, &SectionResources);
			GeometryBatch.Observe(bool(GeometryResolution));
		}
		Timings.Next("DirectionalShadowResources");
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = PreparedView.DirectionalShadows[I];
			FViewResourcePreparation::FBatch ShadowBatch(Demand);
			for (uint32 Index = 0; Index < Shadow.View.CascadeCount; ++Index)
				if (Shadow.StaticMeshes[Index].HasResourceFailure()) Demand.Fail();
			ShadowBatch.Observe(SharedResources.DirectionalShadowRenderer.PrepareResources_RenderThread(CommandList, Scene,
				SharedResources.StaticMeshRenderer, I, Shadow, ResolvedSceneResources.DirectionalShadows[I],
				Telemetry.View, SectionResources, bPrepareOnly));
		}

		Timings.Next("LocalLightResources");
		const auto* MainShadow = PreparedView.GetMainShadow();
		const bool bShadowEnabled = MainShadow && ResolvedSceneResources.DirectionalShadows.front().IsEnabled();

		const auto& Requirements = ViewInfo.Logical.Requirements;
		const auto Receivers = !ViewInfo.NumVisibleLocalLights ? FLocalLightReceivers{} : FindLocalLightReceivers(ViewInfo, ReceiverMeshes);
		if (!Receivers.bDeferred || !FamilyPipelineState.UsesDeferredSceneColor()
			|| View.Settings.DirectionalShadow.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit || View.Settings.DirectionalShadow.bShowContactDebug)
			ViewInfo.StandardDeferredStart = ViewInfo.NumVisibleLocalLights;
		else if (Family.Options.bEnableLocalLightVolumes)
			ViewInfo.StandardDeferredStart = 0;

		const bool bBuildGrid = Receivers.bForward || (Receivers.bDeferred &&
			(Requirements.bIsolatedDeferred || ViewInfo.StandardDeferredStart != 0));
		if (bBuildGrid && Demand.Requests)
		{
			FViewResourcePreparation::FBatch GridBatch(Demand);
			if (!GridBatch.Observe(PrecacheLightGridPipeline())) return ERenderViewResult::RendererResourcesUnavailable;
		}
		auto& Lighting = ResolvedSceneResources.Lighting;
		Lighting = bShadowEnabled
			? BuildViewLightingUniform(ViewInfo.GetMainDirectionalLight(), View, MainShadow->View,
				ResolvedSceneResources.DirectionalShadows.front().Target.Layout)
			: BuildViewLightingUniform(ViewInfo.GetMainDirectionalLight(), View);
		Lighting.NumGridLights = bBuildGrid ? static_cast<uint32>(ViewInfo.NumVisibleLocalLights) : 0;
		if (const auto Light = Scene ? Scene->GetSkyLight_RenderThread() : nullptr)
		{
			Lighting.EnvironmentControl.x = Light->Intensity;
			if (Light->SourceMode == ESkyLightSourceMode::SpecifiedCube)
			{
				const auto Q = Math::Inverse(Light->Rotation);
				Lighting.EnvironmentRotation = FVector4f(float(Q.x), float(Q.y), float(Q.z), float(Q.w));
			}
		}

		if (PreparedView.VolumetricCloud)
		{
			ResolvedSceneResources.VolumetricCloud.emplace();
			ResolvedSceneResources.VolumetricCloud->Weather = PreparedView.VolumetricCloud->Textures.Weather
				? PreparedView.VolumetricCloud->Textures.Weather
				: SharedResources.DefaultTextures.Get_RenderThread(EDefaultTexture::White);
			ResolvedSceneResources.VolumetricCloud->DensitySampler =
				SharedResources.VolumetricCloudRenderer.EnsureDensitySampler_RenderThread();
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::BuildPerViewPipelineState(const FViewInfo& View) const -> FPerViewPipelineState
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildFeaturePlan");
		const auto& PreparedView = *View.Logical.PreparedView;
		const auto& Options = Family.Options;
		FPerViewPipelineState Plan;
		const bool bProductionDeferred = FamilyPipelineState.UsesDeferredSceneColor();
		Plan.AmbientOcclusionRequest = AnalyzeAmbientOcclusionRequest(View, Options, bProductionDeferred);
		Plan.bGBufferDebug = Options.GBufferDebugMode != EGBufferDebugMode::Disabled;
		Plan.bNeedsGBuffer = bProductionDeferred || View.Logical.Requirements.bIsolatedDeferred;
		Plan.ContactShadowRequest = AnalyzeContactShadowRequest(View,
			PreparedView.DirectionalShadows.empty() ? nullptr : &PreparedView.DirectionalShadows.front(), bProductionDeferred);
		return Plan;
	}

} // namespace Durin
