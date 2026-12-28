#include "Renderers/SceneRenderer.h"
#include "DynamicRHI.h"
#include "RHITextureReference.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/RenderStageTimings.h"
#include "Renderers/GPUSceneRendering.h"
#include "GPUScene.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/SceneViewPreparation.h"

#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "Asset/Asset.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Math/Operations.h"
#include "CoreGlobals.h"

namespace Durin
{
	void FSceneRenderer::LaunchShadowGather(FViewInfo& ViewInfo, const Tasks::FTask& Publication)
	{
		auto& Telemetry = ViewInfo.Observation.Telemetry;
		auto& PreparedView = *ViewInfo.Logical.PreparedView;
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
				Shadow.View, Caps->MaxTextureDimension2D))
			{
				if (!bMainLight) Shadow.View.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
				++Telemetry.View.DirectionalShadow.ShadowValidReceiverViews;
				const size_t DiagnosticIndex = static_cast<size_t>(
					Shadow.View.DiagnosticMode
				);
				if (DiagnosticIndex
					< Telemetry.View.DirectionalShadow.ShadowDiagnosticViews.size())
					++Telemetry.View.DirectionalShadow.ShadowDiagnosticViews[DiagnosticIndex];
				Telemetry.View.DirectionalShadow.TotalShadowProjections += Shadow.View.CascadeCount;
				if (bMainLight) Telemetry.View.DirectionalShadow.MainLightCascadeCount = Shadow.View.CascadeCount;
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
				for (uint32 CascadeIndex = 0;
					 CascadeIndex < Shadow.View.CascadeCount;
					 ++CascadeIndex)
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareShadowCascade");
					const auto& Cascade =
						Shadow.View.Cascades[CascadeIndex];
					auto& CascadeTelemetry =
						Telemetry.View.DirectionalShadow.ShadowCascades[CascadeIndex];
					// Projection geometry belongs to the main light. Caster counters aggregate all lights.
					if (bMainLight)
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
		const auto& Settings = ViewInfo.Settings.DirectionalShadow;
		const bool bShadowDiagnostic = Settings.GetMapDiagnostic() != EDirectionalShadowDiagnosticMode::Lit;
		if (Settings.bEnabled && ViewInfo.GetMainDirectionalLight()
			&& (ViewInfo.Settings.Mode.RenderMode == ERenderMode::Lit || bShadowDiagnostic))
		{
			PreparedView.DirectionalShadows.reserve(ViewInfo.VisibleDirectionalLights.size());
			PrepareShadow(*ViewInfo.GetMainDirectionalLight(), true);
			if (FamilyPipelineState.UsesDeferredSceneColor() && (!bShadowDiagnostic || !PreparedView.GetMainShadow()))
			{
				for (const auto* Light : ViewInfo.VisibleDirectionalLights)
					if (Light != ViewInfo.GetMainDirectionalLight() && Light->GetData().bCastShadows)
						PrepareShadow(*Light, false);
			}
		}

		ViewInfo.Logical.ShadowGather = GatherShadowPrimitives(Scene->GetPrimitiveSceneInfos(),
			Scene->GetPrimitiveBounds(), Scene->GetPrimitiveFlagsCompact(), PreparedView.DirectionalShadows,
			ViewInfo.Resolved.Scene.DirectionalShadows, ViewInfo.Observation.Telemetry.View.DirectionalShadow,
			ViewInfo.Logical.bAllowInstanceRanges, Publication);
	}

	auto FSceneRenderer::PrepareView_RenderThread(
		FRHICommandListImmediate& CommandList,
		FViewInfo& ViewInfo
	) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareView");
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		if (!Scene) return ERenderViewResult::RendererResourcesUnavailable;
		auto& PreparedView = *ViewInfo.Logical.PreparedView;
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

	auto FSceneRenderer::ResolveSceneRenderResources_RenderThread(
		FRHICommandListImmediate& CommandList,
		FViewInfo& ViewInfo
	) -> ERenderViewResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ResolveSceneResources");
		RendererPrivate::FRenderStageTimings Timings("ResolveSceneResources");
		auto& PreparedView = *ViewInfo.Logical.PreparedView;
		FResolvedSceneResources& ResolvedSceneResources = ViewInfo.Resolved.Scene;
		Timings.Next("StaticMeshResources");
		FSceneRenderTelemetry& Telemetry = ViewInfo.Observation.Telemetry;
		const FSceneView& View = ViewInfo;
		ResolvedSceneResources.Receiver.Environment = SharedResources.EnvironmentLighting.GetSceneBinding_RenderThread(Scene);
		if (Scene) ResolvedSceneResources.Reflections = Scene->EnvironmentLighting->Reflections.Published;
		Timings.Next("DirectionalShadowResources");
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			auto& Shadow = PreparedView.DirectionalShadows[I];
			SharedResources.DirectionalShadowRenderer.PrepareResources_RenderThread(CommandList,
				I, Shadow, ResolvedSceneResources.DirectionalShadows[I], Telemetry.View);
		}

		Timings.Next("LocalLightResources");
		const auto* MainShadow = PreparedView.GetMainShadow();
		const bool bShadowEnabled = MainShadow && ResolvedSceneResources.DirectionalShadows.front().IsEnabled();
		// An unavailable diagnostic must not suppress regular lighting or post-processing.
		auto& Diagnostic = ViewInfo.Settings.DirectionalShadow.DiagnosticMode;
		if (!bShadowEnabled || (Diagnostic == EDirectionalShadowDiagnosticMode::ContactShadowContribution
			&& (!FamilyPipelineState.UsesDeferredSceneColor() || MainShadow->View.ContactShadowLength <= 0.0f)))
			Diagnostic = EDirectionalShadowDiagnosticMode::Lit;

		using P = RendererPrivate::EMeshPipelinePass;
		const auto LitPasses = ViewInfo.NumVisibleLocalLights ? ResolvedSceneResources.Receiver.LitMeshPassMask : 0;
		const bool Forward = LitPasses & (MeshPassMask(P::Forward) | MeshPassMask(P::SortedTranslucency));
		const bool Deferred = LitPasses & MeshPassMask(P::GBuffer);
		if (!Deferred || !FamilyPipelineState.UsesDeferredSceneColor()
			|| View.Settings.DirectionalShadow.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit)
			ViewInfo.StandardDeferredStart = ViewInfo.NumVisibleLocalLights;
		else if (Family.Options.bEnableLocalLightVolumes)
			ViewInfo.StandardDeferredStart = 0;

		const bool bBuildGrid = Forward || (Deferred && ViewInfo.StandardDeferredStart != 0);
		auto& Lighting = ResolvedSceneResources.Lighting;
		Lighting = bShadowEnabled
			? BuildViewLightingUniform(ViewInfo.GetMainDirectionalLight(), View, MainShadow->View,
				ResolvedSceneResources.DirectionalShadows.front().Target.Layout)
			: BuildViewLightingUniform(ViewInfo.GetMainDirectionalLight(), View);
		Lighting.NumGridLights = bBuildGrid ? static_cast<uint32>(ViewInfo.NumVisibleLocalLights) : 0;
		if (const auto Light = Scene ? Scene->GetSkyLight_RenderThread() : nullptr)
		{
			if (const auto& Sky = ResolvedSceneResources.Receiver.Environment)
			{
				Lighting.EnvironmentControl.x = Light->Intensity;
				Lighting.EnvironmentControl.y = float(Sky->Prefiltered->GetNumMips() - 1);
			}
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
		FPerViewPipelineState Plan;
		const bool bProductionDeferred = FamilyPipelineState.UsesDeferredSceneColor();
		Plan.AmbientOcclusionRequest = AnalyzeAmbientOcclusionRequest(View, bProductionDeferred);
		Plan.bContactShadows = bProductionDeferred && std::ranges::any_of(PreparedView.DirectionalShadows,
			[](const auto& Shadow) { return Shadow.View.ContactShadowLength > 0.0f; });
		return Plan;
	}

} // namespace Durin
