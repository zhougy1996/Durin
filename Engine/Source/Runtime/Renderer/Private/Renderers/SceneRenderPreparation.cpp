#include "Renderers/SceneRenderer.h"
#include "DynamicRHI.h"
#include "Renderers/DirectionalShadowView.h"
#include "Profiling/Profiling.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "SceneView.h"

namespace Durin
{
	auto FSceneRenderer::LaunchShadowGather(FViewInfo& ViewInfo, const Tasks::FTask& Publication) -> Tasks::TTask<bool>
	{
		auto& Shadows = ViewInfo.DirectionalShadows;
		const auto* MainLight = ViewInfo.GetMainDirectionalLight();
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		auto PrepareShadow = [&](const FDirectionalLightSceneProxy& Selected)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.PrepareDirectionalShadows");
			if (!Selected.GetData().bCastShadows) return false;
			FDirectionalShadow Shadow;
			if (!Caps || !TryPrepareDirectionalShadowView(ViewInfo, Selected, Shadow, Caps->MaxTextureDimension2D))
				return false;
			if (&Selected != MainLight) Shadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
			Shadows.push_back(std::move(Shadow));
			return true;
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
			Family.Options.bEnableInstanceRanges, Publication);
	}

} // namespace Durin
