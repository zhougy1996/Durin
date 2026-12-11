#include "Renderers/SceneRenderer.h"
#include "Materials/DefaultMaterialService.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/RenderStageTimings.h"
#include "Renderers/GPUSceneRendering.h"
#include "GPUScene.h"
#include "Renderers/StaticMeshSectionResources.h"
#include "Renderers/SceneRenderingService.h"
#include "Renderers/SceneViewPreparation.h"

#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "Asset/Asset.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Math/Operations.h"
#include "Misc/Time.h"
#include "CoreGlobals.h"

namespace Durin
{
	auto BuildSceneViewRequirements(const FSceneView& View, const FSceneViewRenderOptions& Options,
		const FRendererQualificationPolicy& Qualification) -> FSceneViewRequirements
	{
		FSceneViewRequirements Result;
		Result.MainViewCulling = ResolveMainViewCullingPolicy(View);
		const bool bLit = View.Settings.Mode.RenderMode == ERenderMode::Lit;
		Result.bIsolatedDeferred = Options.DeferredDirectionalDebugMode != EDeferredDirectionalDebugMode::Disabled
			|| Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled
			|| Qualification.bEnableDeferredDirectional;

		const auto DeferredOutput = Options.DeferredDirectionalDebugMode;
		const bool bLocalOutput = DeferredOutput == EDeferredDirectionalDebugMode::Local
			|| DeferredOutput == EDeferredDirectionalDebugMode::Final
			|| (DeferredOutput == EDeferredDirectionalDebugMode::Disabled && Qualification.bEnableDeferredDirectional);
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
		PreparedView.PreparationConfig = Service.GetPreparationConfig_RenderThread(Scene->GetFeatureLevel());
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
			&& Options.bEnableGPUCulling && Options.bEnableDynamicInstancing
			&& !ViewInfo.Logical.Qualification.bDisableISMInstanceRanges;
		auto& Cache = Scene->GetCachedMeshDrawCommands(CommandList, Service.Coordinator.GetGeneration_RenderThread()).MeshPreparation;
		const auto DirtyStaticMeshes = Scene->UpdateStaticMeshes();
		FPrimitiveSceneInfo::CacheMeshDrawCommands(Scene, DirtyStaticMeshes, Service);
		Cache.BeginSubmission();
		const bool bObserveCache = IsViewRenderTelemetryObserved();
		struct FEndCommandSubmission
		{
			FMeshDrawDescriptionCache& Cache;
			FStaticMeshRenderTelemetry::FPreparationCacheObservation* Observation;
			bool bMeasureBytes;
			size_t EvictionsAtStart;

			auto GetEntries() const -> FStaticMeshRenderTelemetry::FPreparationCacheEntries
			{
				return {Cache.Num(), Cache.NumStaticFacts(), Cache.NumStaticSections()};
			}

			~FEndCommandSubmission()
			{
				if (Observation) Observation->BeforeTrim = GetEntries();
				if (bMeasureBytes) Observation->AccountedBytesBeforeTrim = Cache.GetAccountedBytes();
				Cache.EndSubmission();
				if (Observation)
				{
					Observation->AfterTrim = GetEntries();
					Observation->Evictions = Cache.GetEvictions() - EvictionsAtStart;
				}
				if (bMeasureBytes) Observation->AccountedBytesAfterTrim = Cache.GetAccountedBytes();
			}
		} EndCommandSubmission{Cache,
			bObserveCache ? &Telemetry.View.StaticMesh.PreparationCache : nullptr,
			bObserveCache && ViewInfo.Logical.Qualification.bMeasurePreparationCacheMemory, Cache.GetEvictions()};
		if (EndCommandSubmission.Observation)
			EndCommandSubmission.Observation->AtStart = EndCommandSubmission.GetEntries();
		MeshPreparationCache.Commands = &Cache;
		std::optional<FStaticMeshPreparationWork> ReceiverWork;
		if (Options.Environment)
		{
			const FCubeSkyViewEnvironment& Environment = *Options.Environment;
			FRHITexture* Texture = Environment.TextureReference != nullptr ? Environment.TextureReference->GetReferencedTexture_RenderThread() : nullptr;
			if (!Environment.Material || Texture == nullptr
				|| Texture->GetDimension() != ETextureDimension::TextureCube)
			{
				return std::unexpected(ERenderViewResult::RequiredEnvironmentUnavailable);
			}
			PreparedView.Environment.emplace();
			PreparedView.Environment->CubeMaterial = Environment.Material;
			PreparedView.Environment->SkyBox.Rotation = Environment.Rotation;
			PreparedView.Environment->Texture = Texture;
		}
		if (Scene != nullptr)
		{
			FSceneVisibilityResult& Visibility = Service.VisibilityScratch;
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
						Service.Coordinator.GetGeneration_RenderThread(), Output.GetSizeX(), Output.GetSizeY(),
						GRenderFrameCounterRenderThread, FTime::Seconds(), Visibility.SceneInfos);
					Telemetry.View.Visibility.OcclusionCulledPrimitives = Before - Visibility.SceneInfos.size();
				}
				else DrawViewState->HZBOcclusionTester.Invalidate();
			}
			PreparedView.Receiver.CullingFrustum = ViewInfo.Logical.Requirements.MainViewCulling.Frustum;
			ReceiverWork.emplace(BeginStaticMeshView_RenderThread(CommandList, Visibility.SceneInfos, ViewInfo,
				ViewInfo.Settings.Mode.RasterMode, ERenderPreparationMode::Full, &MeshPreparationCache));
			Visibility.SceneInfos.clear();
			if (ViewInfo.Logical.Requirements.bDirectionalShadow && ViewInfo.Logical.MainDirectionalLight)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareDirectionalShadows");
				++Telemetry.View.DirectionalShadow.ShadowSelectedLights;
				const auto& Selected =
					*ViewInfo.Logical.MainDirectionalLight;
				const auto ShadowPreparationStart =
					std::chrono::steady_clock::now();
				PreparedView.DirectionalShadow.emplace();
				if (TryPrepareDirectionalShadowView(
						ViewInfo, Selected.GetDesc().Id, Selected.GetData(),
						PreparedView.DirectionalShadow->View
					))
				{
					++Telemetry.View.DirectionalShadow.ShadowValidReceiverViews;
					const size_t DiagnosticIndex = static_cast<size_t>(
						PreparedView.DirectionalShadow->View.DiagnosticMode
					);
					if (DiagnosticIndex
						< Telemetry.View.DirectionalShadow.ShadowDiagnosticViews.size())
						++Telemetry.View.DirectionalShadow.ShadowDiagnosticViews[DiagnosticIndex];
					Telemetry.View.DirectionalShadow.ShadowCandidate =
						PreparedView.DirectionalShadow->View.Candidate;
					Telemetry.View.DirectionalShadow.ShadowCascadeCount =
						PreparedView.DirectionalShadow->View.CascadeCount;
					const FDirectionalShadowFilter& Filter =
						PreparedView.DirectionalShadow->View.Cascades[0].Filter;
					const size_t QualityIndex = static_cast<size_t>(Filter.Quality);
					if (QualityIndex < Telemetry.View.DirectionalShadow.ShadowQualityViews.size())
						++Telemetry.View.DirectionalShadow.ShadowQualityViews[QualityIndex];
					Telemetry.View.DirectionalShadow.ShadowComparisonOperations +=
						Filter.ComparisonOperations;
					Telemetry.View.DirectionalShadow.ShadowTransitionComparisonOperations +=
						PreparedView.DirectionalShadow->View.CascadeCount > 1 ? 2u * Filter.ComparisonOperations : Filter.ComparisonOperations;
					Telemetry.View.DirectionalShadow.ShadowGuardTexels +=
						Filter.GuardTexels;
					Telemetry.View.DirectionalShadow.ShadowInvalidQualityFallbacks +=
						Filter.bUsedInvalidQualityFallback ? 1u : 0u;
					const auto DiscoveryStart = std::chrono::steady_clock::now();
					const auto CasterTable =
						PrepareDirectionalShadowCasterTable(
							*Scene, PreparedView.DirectionalShadow->View
						);
					Telemetry.View.DirectionalShadow.ShadowDiscoveryMembershipNanoseconds =
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now() - DiscoveryStart
						)
												.count());
					auto& CascadeWork = ViewInfo.Logical.PendingShadowCascades;
					CascadeWork.reserve(PreparedView.DirectionalShadow->View.CascadeCount);
					for (uint32 CascadeIndex = 0;
						CascadeIndex < PreparedView.DirectionalShadow->View.CascadeCount; ++CascadeIndex)
					{
						const auto Start = std::chrono::steady_clock::now();
						CascadeWork.push_back(BeginStaticMeshView_RenderThread(CommandList, CasterTable.Cascades[CascadeIndex].SceneInfos,
							PreparedView.DirectionalShadow->View.Cascades[CascadeIndex].CasterView,
							ERasterMode::Solid, ERenderPreparationMode::ShadowDepth, &MeshPreparationCache));
						Telemetry.View.DirectionalShadow.ShadowStaticSplinePreparationNanoseconds +=
							static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
								std::chrono::steady_clock::now() - Start).count());
					}
					Telemetry.View.DirectionalShadow.ShadowSceneTraversals =
						CasterTable.SceneTraversals;
					Telemetry.View.DirectionalShadow.ShadowUniqueSubmittedCasters =
						CasterTable.UniqueSubmitted;
					Telemetry.View.DirectionalShadow.ShadowUniqueHiddenCasters =
						CasterTable.UniqueHidden;
					Telemetry.View.DirectionalShadow.ShadowUniqueEligibleStaticMeshCasters =
						CasterTable.UniqueEligibleStaticMeshes;
					Telemetry.View.DirectionalShadow.ShadowUniqueEligibleSplineMeshCasters =
						CasterTable.UniqueEligibleSplineMeshes;
					Telemetry.View.DirectionalShadow.ShadowCascadeClassificationTests =
						CasterTable.CascadeClassificationTests;
					Telemetry.View.DirectionalShadow.ShadowMembershipPopcount =
						CasterTable.MembershipPopcount;
					Telemetry.View.DirectionalShadow.ShadowTemporaryBytes =
						CasterTable.TemporaryBytes;
					for (uint32 CascadeIndex = 0;
						 CascadeIndex < PreparedView.DirectionalShadow->View.CascadeCount;
						 ++CascadeIndex)
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareShadowCascade");
						const auto& Cascade =
							PreparedView.DirectionalShadow->View.Cascades[CascadeIndex];
						auto& CascadeTelemetry =
							Telemetry.View.DirectionalShadow.ShadowCascades[CascadeIndex];
						CascadeTelemetry.NearDepth = Cascade.NearDepth;
						CascadeTelemetry.FarDepth = Cascade.FarDepth;
						CascadeTelemetry.TransitionStartDepth =
							Cascade.TransitionStartDepth;
						CascadeTelemetry.TexelWorldSizeX = Cascade.TexelWorldSize.x;
						CascadeTelemetry.TexelWorldSizeY = Cascade.TexelWorldSize.y;
						CascadeTelemetry.ComparisonOperations =
							Cascade.Filter.ComparisonOperations;
						CascadeTelemetry.GuardTexels = Cascade.Filter.GuardTexels;
						Telemetry.View.DirectionalShadow.ShadowBiasFallbacks +=
							Cascade.Bias.bUsedFallback ? 1u : 0u;
						Telemetry.View.DirectionalShadow.ShadowBiasClamps +=
							Cascade.Bias.bTotalClamped ? 1u : 0u;
						const FDirectionalShadowCasterCandidates& Casters =
							CasterTable.Cascades[CascadeIndex];
						CascadeTelemetry.SubmittedCasters = Casters.Submitted;
						CascadeTelemetry.HiddenCasters = Casters.Hidden;
						CascadeTelemetry.CulledCasters = Casters.Culled;
						CascadeTelemetry.InvalidBoundsFallbacks =
							Casters.InvalidBoundsFallbacks;
						Telemetry.View.DirectionalShadow.ShadowSubmittedCasters += Casters.Submitted;
						Telemetry.View.DirectionalShadow.ShadowHiddenCasters += Casters.Hidden;
						Telemetry.View.DirectionalShadow.ShadowCulledCasters += Casters.Culled;
						Telemetry.View.DirectionalShadow.ShadowInvalidBoundsFallbacks +=
							Casters.InvalidBoundsFallbacks;
					}
					Telemetry.View.DirectionalShadow.ShadowLogicalPreparationNanoseconds =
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
					Telemetry.View.DirectionalShadow.ShadowLogicalPreparationNanoseconds =
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now()
												- ShadowPreparationStart
						)
												.count());
					PreparedView.DirectionalShadow.reset();
				}
				else
				{
					PreparedView.DirectionalShadow.reset();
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
					CalculateVolumetricCloudLightingKey(ViewInfo.Logical.MainDirectionalLight);
				PreparedView.VolumetricCloud->Parameters =
					BuildVolumetricCloudParameters(
						Cloud.Desc.Data, ViewInfo.Logical.MainDirectionalLight);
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

	auto FSceneRenderer::FinishShadowCascade(FViewInfo& ViewInfo, uint32 Index) -> void
	{
		auto& Shadow = *ViewInfo.Logical.PreparedView->DirectionalShadow;
		auto& Telemetry = ViewInfo.Observation.Telemetry.View.DirectionalShadow;
		const auto Start = FTime::Nanoseconds();
		auto& Meshes = Shadow.StaticMeshes[Index];
		Meshes = FinishStaticMeshView(std::move(ViewInfo.Logical.PendingShadowCascades[Index]));
		Telemetry.ShadowStaticSplinePreparationNanoseconds += FTime::Nanoseconds() - Start;

		const auto& Bias = Shadow.View.Cascades[Index].Bias;
		for (auto* Bucket : {&Meshes.Opaque, &Meshes.Masked})
			for (auto& Draw : *Bucket)
				Draw.RasterBias = {Bias.RasterConstant, Bias.RasterSlope, Bias.RasterClamp};

		Telemetry.ShadowSortingBatchingNanoseconds += Meshes.SortingNanoseconds;
		Telemetry.ShadowStaticSplinePrimitiveFactBuilds += Meshes.SharedPrimitiveFactBuilds;
		Telemetry.ShadowSelectedLODFactBuilds += Meshes.SelectedLODFactBuilds;
		Telemetry.ShadowStaticSplineSectionFactBuilds += Meshes.SharedSectionFactBuilds;
		auto& Cascade = Telemetry.ShadowCascades[Index];
		Cascade.PreparedStaticMeshCasters = Meshes.PreparedLocalPrimitives;
		Cascade.PreparedSplineMeshCasters = Meshes.PreparedSplinePrimitives;
		Cascade.PreparedTriangles = Meshes.SelectedTriangles;
		Telemetry.ShadowPreparedStaticMeshCasters += Cascade.PreparedStaticMeshCasters;
		Telemetry.ShadowPreparedSplineMeshCasters += Cascade.PreparedSplineMeshCasters;
		Telemetry.ShadowPreparedTriangles += Cascade.PreparedTriangles;
		Telemetry.ShadowLogicalPreparationNanoseconds += FTime::Nanoseconds() - Start;
	}

	auto FSceneRenderer::CollectViewGPUScene(FViewInfo& ViewInfo) -> ERenderViewResult
	{
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		auto Dynamic = std::make_shared<FGPUSceneDynamicContext>(Scene ? Scene->GPUScene : nullptr);
		ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives = CollectGPUScenePrimitives(PreparedView.Receiver.StaticMeshes, Dynamic);
		if (ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives.size() != PreparedView.Receiver.StaticMeshes.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
		if (PreparedView.DirectionalShadow)
		{
			for (uint32 Cascade = 0; Cascade < PreparedView.DirectionalShadow->View.CascadeCount; ++Cascade)
			{
				const auto& Prepared = PreparedView.DirectionalShadow->StaticMeshes[Cascade];
				auto& Resolved = ResolvedSceneResources.DirectionalShadow->StaticMeshes[Cascade];
				Resolved.GPUScenePrimitives = CollectGPUScenePrimitives(Prepared, Dynamic);
				if (Resolved.GPUScenePrimitives.size() != Prepared.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
			}
		}
		ResolvedSceneResources.Receiver.StaticMeshes.GPUSceneDynamicContext = Dynamic;
		if (ResolvedSceneResources.DirectionalShadow)
			for (auto& Resolved : ResolvedSceneResources.DirectionalShadow->StaticMeshes) Resolved.GPUSceneDynamicContext = Dynamic;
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
			View.Logical.Requirements.bEvaluateDeferredLocalLights && (View.PostRenderBasePass
				|| std::ranges::any_of(Meshes.Opaque, WritesLitGBuffer) || std::ranges::any_of(Meshes.Masked, WritesLitGBuffer))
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
		ResolvedSceneResources.Receiver.StaticMeshes.Environment = Service.EnvironmentLighting.GetSceneBinding_RenderThread(Scene);
		FStaticMeshSectionResourceContext SectionResources;
		{
			FViewResourcePreparation::FBatch GeometryBatch(Demand);
			if (ReceiverMeshes.HasResourceFailure()) Demand.Fail();
			const FGeometryResolutionResult GeometryResolution =
				Service.StaticMeshRenderer.PrepareResources_RenderThread(CommandList, ReceiverMeshes,
					ResolvedSceneResources.Receiver.StaticMeshes, &SectionResources);
			GeometryBatch.Observe(bool(GeometryResolution));
		}
		Timings.Next("DirectionalShadowResources");
		if (PreparedView.DirectionalShadow)
		{
			FViewResourcePreparation::FBatch ShadowBatch(Demand);
			for (uint32 Index = 0; Index < PreparedView.DirectionalShadow->View.CascadeCount; ++Index)
				if (PreparedView.DirectionalShadow->StaticMeshes[Index].HasResourceFailure()) Demand.Fail();
			const bool bAllCastersReady = Service.DirectionalShadowRenderer.PrepareResources_RenderThread(CommandList, Scene,
				Service.StaticMeshRenderer, *PreparedView.DirectionalShadow, *ResolvedSceneResources.DirectionalShadow,
				Telemetry.View, SectionResources, bPrepareOnly);
			ShadowBatch.Observe(bAllCastersReady);
		}

		Timings.Next("LocalLightResources");
		const bool bShadowEnabled = ResolvedSceneResources.DirectionalShadow
			&& ResolvedSceneResources.DirectionalShadow->bEnabled;
		FRHITexture* DirectionalShadowTexture =
			bShadowEnabled ? Service.DirectionalShadowRenderer.GetTexture_RenderThread() : nullptr;
		FRHISampler* DirectionalShadowSampler =
			bShadowEnabled ? Service.DirectionalShadowRenderer.GetSampler_RenderThread() : nullptr;
		ResolvedSceneResources.Receiver.StaticMeshes.DirectionalShadowTexture =
			DirectionalShadowTexture;
		ResolvedSceneResources.Receiver.StaticMeshes.DirectionalShadowSampler =
			DirectionalShadowSampler;

		auto& Resources = ResolvedSceneResources.Lighting;
		const auto* Capabilities = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		if (!Capabilities || Capabilities->MaxStorageBufferRange < sizeof(FForwardLocalLightUniform))
			return ERenderViewResult::RendererResourcesUnavailable;
		const bool MeasureLights = ViewInfo.Logical.Qualification.bMeasureLocalLights;
		const auto PackStart = MeasureLights ? FTime::Nanoseconds() : 0;
		const auto& Requirements = ViewInfo.Logical.Requirements;
		if (Requirements.bSelectLocalLights)
		{
			const auto& Frustum = Requirements.MainViewCulling.Frustum;
			Resources.PackedLocalLights = BuildLocalLightRecords(SortedLights, View,
				Views.size() > 1 && Frustum ? &*Frustum : nullptr);
		}
		if (MeasureLights) Telemetry.View.Lighting.PackNanoseconds = FTime::Nanoseconds() - PackStart;
		const auto& Records = Resources.PackedLocalLights.Records;
		const auto Receivers = Records.empty() ? FLocalLightReceivers{} : FindLocalLightReceivers(ViewInfo, ReceiverMeshes);
		if (Receivers.bDeferred && FamilyPipelineState.UsesDeferredSceneColor() && !ViewInfo.Logical.Qualification.bForceClusteredPointLights
			&& View.Settings.DirectionalShadow.DiagnosticMode == EDirectionalShadowDiagnosticMode::Lit && !View.Settings.DirectionalShadow.bShowContactDebug)
			Resources.NumDeferredPointLights = uint32(Resources.PackedLocalLights.NumPointLights);
		const bool bBuildGrid = Receivers.bForward || (Receivers.bDeferred &&
			(Requirements.bIsolatedDeferred || Records.size() > Resources.NumDeferredPointLights));
		if (bBuildGrid)
		{
			Resources.LocalLightGrid = BuildLocalLightGrid(View, Records, Capabilities->MaxStorageBufferRange);
			const auto& Grid = Resources.LocalLightGrid;
			const uint32 Bytes = Grid.BufferBytes;
			if (!Bytes) return ERenderViewResult::RendererResourcesUnavailable;
			for (size_t Axis = 0; Axis < Grid.Groups.size(); ++Axis)
				if (Grid.Groups[Axis] > Capabilities->MaxComputeWorkGroupCount[Axis]) return ERenderViewResult::RendererResourcesUnavailable;
			Resources.GridPipeline = PrepareLightGridPipeline();
			if (!Resources.GridPipeline) return ERenderViewResult::RendererResourcesUnavailable;
			FViewResourcePreparation::FBatch GridBatch(Demand);
			GridBatch.Add(Resources.GridPipeline);
			const auto State = Resources.GridPipeline->GetState();
			if (State == ERHIPipelineState::Failed || State == ERHIPipelineState::Canceled)
				return ERenderViewResult::RendererResourcesUnavailable;
			if (!bPrepareOnly && State != ERHIPipelineState::Ready) return ERenderViewResult::RendererResourcesPending;
			const auto DeviceAllocatedBytes = [] {
				return GDynamicRHI->RHIGetMemoryStatistics().Classes[
					static_cast<uint32>(ERHIMemoryAllocationClass::DeviceLocal)].AllocationBytes;
			};
			const uint64 Before = MeasureLights ? DeviceAllocatedBytes() : 0;
			if (!ViewInfo.Logical.Qualification.bFailLocalLightAllocation)
				Resources.LocalBuffer = GDynamicRHI->RHICreateBuffer(CommandList,
					FRHIBufferCreateDesc::Create("View.LocalLights", Bytes, sizeof(uint32),
						EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::UnorderedAccess));
			if (MeasureLights) Telemetry.View.Lighting.LocalDeviceAllocationBytes = DeviceAllocatedBytes() - Before;
		}
		else
		{
			// A lit permutation still reflects the descriptor when its runtime count is zero.
			if (!Service.EmptyLocalLights)
				Service.EmptyLocalLights = GDynamicRHI->RHICreateBuffer(CommandList, FRHIBufferCreateDesc::Create("View.EmptyLocalLights",
					sizeof(FForwardLocalLightUniform), sizeof(FForwardLocalLightUniform), EBufferUsageFlags::StructuredBuffer));
			Resources.LocalBuffer = Service.EmptyLocalLights;
		}
		if (!Resources.LocalBuffer) return ERenderViewResult::RendererResourcesUnavailable;
		FViewLightingUniform Lighting = BuildViewLightingUniform(
			ViewInfo.Logical.MainDirectionalLight, View,
			bShadowEnabled && DirectionalShadowTexture != nullptr
				&& DirectionalShadowSampler != nullptr
				? &PreparedView.DirectionalShadow->View : nullptr);
		Lighting.Counts[1] = bBuildGrid ? static_cast<uint32>(Records.size()) : 0;
		Resources.NumDirectionalLights = Lighting.Counts[0];
        if (Scene)
            if (const auto Light = Scene->GetSkyLight_RenderThread())
            {
                Lighting.EnvironmentControl.x = Light->Intensity;
                if (Light->SourceMode == ESkyLightSourceMode::SpecifiedCube)
                {
                    const auto Q = Math::Inverse(Light->Rotation);
                    Lighting.EnvironmentRotation = FVector4f(float(Q.x),float(Q.y),float(Q.z),float(Q.w));
                }
            }
		ResolvedSceneResources.Lighting.UniformBuffer =
			CommandList.CreateUniformBufferRange(&Lighting, sizeof(Lighting));
		if (ResolvedSceneResources.Lighting.UniformBuffer.Buffer == nullptr
			|| ResolvedSceneResources.Lighting.UniformBuffer.Size != sizeof(Lighting))
			return ERenderViewResult::RendererResourcesUnavailable;

		Telemetry.View.Lighting.PackedLightBytes = sizeof(Lighting);

		if (PreparedView.VolumetricCloud)
		{
			ResolvedSceneResources.VolumetricCloud.emplace();
			ResolvedSceneResources.VolumetricCloud->Weather = PreparedView.VolumetricCloud->Textures.Weather
				? PreparedView.VolumetricCloud->Textures.Weather
				: Service.DefaultTextures.Get_RenderThread(EDefaultTexture::White);
			ResolvedSceneResources.VolumetricCloud->DensitySampler =
				Service.VolumetricCloudRenderer.EnsureDensitySampler_RenderThread();
		}
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::BuildPerViewPipelineState(const FViewInfo& View) const -> FPerViewPipelineState
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.BuildFeaturePlan");
		const auto& PreparedView = *View.Logical.PreparedView;
		const auto& Options = Family.Options;
		const auto& Qualification = View.Logical.Qualification;
		FPerViewPipelineState Plan;
		const bool bProductionDeferred = FamilyPipelineState.UsesDeferredSceneColor();
		Plan.AmbientOcclusionRequest = AnalyzeAmbientOcclusionRequest(View, Options, Qualification, bProductionDeferred);
		Plan.bGBufferDebug = Options.GBufferDebugMode != EGBufferDebugMode::Disabled;
		Plan.bNeedsGBuffer = bProductionDeferred || View.Logical.Requirements.bIsolatedDeferred
			|| Plan.AmbientOcclusionRequest.has_value() || Qualification.bEnableGBuffer;
		Plan.ContactShadowRequest = AnalyzeContactShadowRequest(View,
			PreparedView.DirectionalShadow ? &*PreparedView.DirectionalShadow : nullptr, Qualification, bProductionDeferred);
		return Plan;
	}

} // namespace Durin
