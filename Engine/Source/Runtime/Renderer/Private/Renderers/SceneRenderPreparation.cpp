#include "Renderers/SceneRenderer.h"
#include "DynamicRHI.h"
#include "Renderers/ShadowMapLayout.h"
#include "RHITextureReference.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/RenderStageTimings.h"
#include "Renderers/GPUSceneRendering.h"
#include "GPUScene.h"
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
		FViewInfo& ViewInfo
	) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareView");
		const FSceneViewRenderOptions& Options = Family.Options;
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		if (!Scene) return ERenderViewResult::RendererResourcesUnavailable;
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
		ViewInfo.Logical.MeshPreparation = std::make_unique<FViewInfo::FLogical::FMeshPreparation>();
		auto& Pending = *ViewInfo.Logical.MeshPreparation;
		auto& MeshPreparationCache = Pending.Cache;
		MeshPreparationCache.bAllowInstanceRanges = FamilyPipelineState.UsesDeferredSceneColor()
			&& Options.bEnableDynamicInstancing;
		auto* Preparation = Scene->FindMeshPreparation();
		if (!Preparation) return ERenderViewResult::RendererResourcesUnavailable;
		Preparation->BeginSubmission();
		MeshPreparationCache.Commands = Preparation;
		const auto Policy = MeshPreparationPolicy();
#if DURIN_BUILD_SHIPPING
		constexpr bool bMeasure = false;
#else
		static const bool bMeasure = [] {
			const auto* Value = std::getenv("DURIN_SHADOW_OVERLAP");
			return Value && std::string_view(Value) == "1";
		}();
#endif
		{
			auto& Visibility = ViewInfo.Logical.Visibility;
			if (Visibility.PendingTests)
			{
				PreparedView.OcclusionHistoryHits = Visibility.PendingTests->HistoryHits;
				PreparedView.OcclusionFeedback = ViewInfo.Transaction.ViewState->HZBOcclusionTester.Prepare(
					CommandList, std::move(Visibility.PendingTests));
			}
			Visibility.Occlusion.reset();
			Telemetry.View.Visibility = Visibility.Counts;
			PreparedView.Receiver.CullingFrustum = ViewInfo.Logical.Requirements.MainViewCulling.Frustum;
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
					auto CasterTable =
						PrepareDirectionalShadowCasterTable(
							*Scene, Shadow.View.GetProjections()
						);
					Telemetry.View.DirectionalShadow.ShadowDiscoveryMembershipNanoseconds +=
						static_cast<uint64>(std::chrono::duration_cast<
												std::chrono::nanoseconds>(
												std::chrono::steady_clock::now() - DiscoveryStart
						)
												.count());
					for (uint32 Index = 0; Index < Shadow.View.CascadeCount; ++Index)
					{
						const auto& Cascade = Shadow.View.Cascades[Index];
						auto& Packet = Pending.Casters.emplace_back(Cascade.CasterView,
							std::move(CasterTable.Cascades[Index].SceneInfos), Policy, bMeasure);
						Packet.Destination = &Shadow.StaticMeshes[Index];
						Packet.ThreadBoundIndices = std::move(CasterTable.Cascades[Index].ThreadBoundIndices);
						Packet.RasterBias = {Cascade.Bias.RasterConstant, Cascade.Bias.RasterSlope, Cascade.Bias.RasterClamp};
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
		{
			const auto ReceiverStart = bMeasure ? FTime::Nanoseconds() : 0;
			auto& Visibility = ViewInfo.Logical.Visibility;
			Pending.Work.reserve(1 + Pending.Casters.size());
			Pending.Work.push_back(BeginStaticMeshView_RenderThread(CommandList, Visibility.SceneInfos, ViewInfo,
				ViewInfo.Settings.Mode.RasterMode, ERenderPreparationMode::Full, &MeshPreparationCache, &Visibility,
				nullptr, &PreparedView.Receiver.StaticMeshes));
			if (bMeasure)
			{
				Pending.ReceiverStart = ReceiverStart;
				Pending.ReceiverEnd = FTime::Nanoseconds();
			}
			Visibility.SceneInfos.clear();
			for (auto& Packet : Pending.Casters) Packet.GatherThreadBound();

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
					if (!Reference || Reference->IsDefaultTexture()) return nullptr;
					auto* Texture = Reference->GetReferencedTexture_RenderThread();
					return Texture->GetDimension() == Dimension ? Texture : nullptr;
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
		return ERenderViewResult::Success;
	}

	auto FSceneRenderer::PrepareFamilyMeshes(FRHICommandListImmediate& Commands) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareFamilyMeshes");
		std::vector<Tasks::FTask> Prerequisites;
		for (auto& View : Views)
			for (auto& Packet : View.Logical.MeshPreparation->Casters)
				if (!Packet.Ready.IsCompleted()) Prerequisites.push_back(Packet.Ready);
		// All immutable gathers and owner callbacks have started. Shared admission
		// consumes them in view/light/cascade order, independent of completion order.
		if (!Prerequisites.empty()) require(Tasks::Wait(Prerequisites));
		Prerequisites.clear();
		for (auto& View : Views)
		{
			auto& Pending = *View.Logical.MeshPreparation;
			auto& Stats = View.Observation.Telemetry.View.DirectionalShadow;
			for (auto& Packet : Pending.Casters)
			{
				if (!Packet.bSucceeded) return false;
				const auto Start = FTime::Nanoseconds();
				Pending.Work.push_back(BeginStaticMeshView_RenderThread(Commands, Packet.Infos, Packet.View,
					ERasterMode::Solid, ERenderPreparationMode::ShadowDepth, &Pending.Cache, nullptr, &Packet, Packet.Destination));
				const auto Duration = FTime::Nanoseconds() - Start;
				Stats.ShadowStaticSplinePreparationNanoseconds += Duration;
				Stats.ShadowLogicalPreparationNanoseconds += Duration;
				if (Pending.ReceiverEnd)
				{
					const auto First = std::max(Packet.Start, Pending.ReceiverStart);
					const auto Last = std::min(Packet.End, Pending.ReceiverEnd);
					DURIN_INFO("ShadowOverlap casters={} async={} gather_ns={} receiver_ns={} overlap_ns={}",
						Packet.Infos.size(), Packet.Ready.IsValid(), Packet.End - Packet.Start,
						Pending.ReceiverEnd - Pending.ReceiverStart, Last > First ? Last - First : 0);
				}
			}
			for (const auto& Work : Pending.Work)
				if (!Work.Completion.IsCompleted()) Prerequisites.push_back(Work.Completion);
		}
		// GPUScene needs the final primitive counts from every receiver and cascade.
		if (!Prerequisites.empty()) require(Tasks::Wait(Prerequisites));
		return true;
	}


	auto FSceneRenderer::FinishViewCollection(FViewInfo& ViewInfo) -> ERenderViewResult
	{
		auto& PreparedView = *ViewInfo.Logical.PreparedView;
		ViewInfo.Logical.MeshPreparation.reset();
		if (PreparedView.Receiver.StaticMeshes.bPreparationFailed) return ERenderViewResult::RendererResourcesUnavailable;
		ViewInfo.Observation.Telemetry.View.CombinedTranslucentGeometryDraws = PreparedView.Receiver.StaticMeshes.Translucent.size();
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(PreparedView.Receiver.StaticMeshes, GPUSceneDynamicContext);
		if (ResolvedSceneResources.Receiver.StaticMeshes.GPUScenePrimitives.Records.size() != PreparedView.Receiver.StaticMeshes.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
		ResolvedSceneResources.DirectionalShadows.resize(PreparedView.DirectionalShadows.size());
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			auto& Shadow = PreparedView.DirectionalShadows[I];
			for (uint32 Cascade = 0; Cascade < Shadow.View.CascadeCount; ++Cascade)
			{
				if (Shadow.StaticMeshes[Cascade].bPreparationFailed) return ERenderViewResult::RendererResourcesUnavailable;
				const auto& Prepared = Shadow.StaticMeshes[Cascade];
				auto& Resolved = ResolvedSceneResources.DirectionalShadows[I].StaticMeshes[Cascade];
				Resolved.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Prepared, GPUSceneDynamicContext);
				if (Resolved.GPUScenePrimitives.Records.size() != Prepared.Primitives.size()) return ERenderViewResult::RendererResourcesUnavailable;
			}
		}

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
			const auto& Material = Draw.Command->Material->GetRenderingThreadProperties();
			return !Material.bIsSky && Material.ShadingModel != EMaterialShadingModel::Unlit;
		};
		const auto WritesLitGBuffer = [&](const FPreparedStaticMeshDraw& Draw) {
			return IsLit(Draw) && Draw.Command->bSupportsGBuffer &&
				Draw.Command->Material->GetRenderingThreadProperties().ShadingModel != EMaterialShadingModel::SingleLayerWater;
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
		FViewInfo& ViewInfo
	) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ResolveSceneResources");
		RendererPrivate::FRenderStageTimings Timings("ResolveSceneResources");
		const auto& PreparedView = *ViewInfo.Logical.PreparedView;
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		Timings.Next("StaticMeshResources");
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const FSceneView& View = ViewInfo;
		const auto& ReceiverMeshes = PreparedView.Receiver.StaticMeshes;
		if (ReceiverMeshes.bPreparationFailed) return ERenderViewResult::RendererResourcesUnavailable;
		ResolvedSceneResources.Receiver.StaticMeshes.Environment = SharedResources.EnvironmentLighting.GetSceneBinding_RenderThread(Scene);
		Timings.Next("DirectionalShadowResources");
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = PreparedView.DirectionalShadows[I];
			SharedResources.DirectionalShadowRenderer.PrepareResources_RenderThread(CommandList, Scene,
				SharedResources.StaticMeshRenderer, I, Shadow, ResolvedSceneResources.DirectionalShadows[I],
				Telemetry.View, GPUSceneDynamicContext);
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
