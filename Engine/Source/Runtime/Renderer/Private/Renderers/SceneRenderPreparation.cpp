#include "Renderers/SceneRenderer.h"
#include "DynamicRHI.h"
#include "Renderers/DirectionalShadowView.h"
#include "Profiling/Profiling.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Misc/Time.h"

namespace Durin
{
	auto FSceneRenderer::LaunchShadowGather(FViewInfo& ViewInfo, const Tasks::FTask& Publication) -> Tasks::TTask<bool>
	{
		auto& Telemetry = ViewInfo.Telemetry;
		auto& Shadows = ViewInfo.DirectionalShadows;
		const auto* MainLight = ViewInfo.GetMainDirectionalLight();
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		auto PrepareShadow = [&](const FDirectionalLightSceneProxy& Selected)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareDirectionalShadows");
			++Telemetry.View.DirectionalShadow.ShadowSelectedLights;
			if (!Selected.GetData().bCastShadows) return false;
			const auto ShadowPreparationStart = FTime::Nanoseconds();
			const bool bMainLight = &Selected == MainLight;
			FDirectionalShadow Shadow;
			const bool bFitted = Caps && TryPrepareDirectionalShadowView(ViewInfo, Selected, Shadow, Caps->MaxTextureDimension2D);
			if (bFitted)
			{
				if (!bMainLight) Shadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
				++Telemetry.View.DirectionalShadow.ShadowValidReceiverViews;
				const size_t DiagnosticIndex = static_cast<size_t>(
					Shadow.DiagnosticMode
				);
				if (DiagnosticIndex
					< Telemetry.View.DirectionalShadow.ShadowDiagnosticViews.size())
					++Telemetry.View.DirectionalShadow.ShadowDiagnosticViews[DiagnosticIndex];
				Telemetry.View.DirectionalShadow.TotalShadowProjections += Shadow.NumCascades();
				if (bMainLight) Telemetry.View.DirectionalShadow.MainLightCascadeCount = Shadow.NumCascades();
				const FDirectionalShadowFilter& Filter =
					Shadow.Cascades[0].Filter;
				const size_t QualityIndex = static_cast<size_t>(Filter.Quality);
				if (QualityIndex < Telemetry.View.DirectionalShadow.ShadowQualityViews.size())
					++Telemetry.View.DirectionalShadow.ShadowQualityViews[QualityIndex];
				Telemetry.View.DirectionalShadow.ShadowComparisonOperations +=
					Filter.ComparisonOperations;
				Telemetry.View.DirectionalShadow.ShadowTransitionComparisonOperations +=
					Shadow.NumCascades() > 1 ? 2u * Filter.ComparisonOperations : Filter.ComparisonOperations;
				Telemetry.View.DirectionalShadow.ShadowGuardTexels +=
					Filter.GuardTexels;
				Telemetry.View.DirectionalShadow.ShadowInvalidQualityFallbacks +=
					Filter.bUsedInvalidQualityFallback ? 1u : 0u;
				for (uint32 CascadeIndex = 0;
					 CascadeIndex < Shadow.NumCascades();
					 ++CascadeIndex)
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareShadowCascade");
					const auto& Cascade =
						Shadow.Cascades[CascadeIndex];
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
				Shadows.push_back(std::move(Shadow));
			}
			else ++Telemetry.View.DirectionalShadow.ShadowInvalidReceiverViews;
			Telemetry.View.DirectionalShadow.ShadowLogicalPreparationNanoseconds += FTime::Nanoseconds() - ShadowPreparationStart;
			return bFitted;
		};
		const auto& Settings = ViewInfo.Settings.DirectionalShadow;
		const bool bShadowDiagnostic = Settings.GetMapDiagnostic() != EDirectionalShadowDiagnosticMode::Lit;
		if (Settings.bEnabled && MainLight
			&& (ViewInfo.Settings.Mode.RenderMode == ERenderMode::Lit || bShadowDiagnostic))
		{
			Shadows.reserve(ViewInfo.VisibleDirectionalLights.size());
			const bool bMainFitted = PrepareShadow(*MainLight);
			if (FamilyPipelineState.UsesDeferredSceneColor() && (!bShadowDiagnostic || !bMainFitted))
			{
				for (const auto* Light : ViewInfo.VisibleDirectionalLights)
					if (Light != MainLight && Light->GetData().bCastShadows) PrepareShadow(*Light);
			}
		}

		return GatherShadowPrimitives(Scene->GetPrimitiveSceneInfos(),
			Scene->GetPrimitiveBounds(), Scene->GetPrimitiveFlagsCompact(), Shadows,
			Telemetry.View.DirectionalShadow, Family.Options.bEnableInstanceRanges, Publication);
	}

} // namespace Durin
