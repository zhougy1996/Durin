#pragma once

#include "CoreMinimal.h"

#include "GBufferGraphOutput.h"
#include "IRendererModule.h"
#include "LightSceneInfo.h"
#include "RDG/RDGParameters.h"
#include "RendererAPI.h"
#include "RHIResources.h"
#include "SceneView.h"

#include "Renderers/ForwardLighting.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "ViewRenderStatistics.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneViewTemporalContext.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/ViewUniformBuffer.h"

namespace Durin
{
	class FSceneViewState;
	struct FOcclusionFeedback;

	struct FViewInfo final : FSceneView
	{
		// Scene indices address visibility. Deferred and grid indices count only visible local lights.
		std::vector<FVisibleLightViewInfo> VisibleLightInfos;
		// Ordered by component ID. Forward shading selects one entry, deferred shading visits all.
		std::vector<const FDirectionalLightSceneProxy*> VisibleDirectionalLights;
		const FDirectionalLightSceneProxy* MainDirectionalLight = nullptr;
		std::array<const FDirectionalLightSceneProxy*, 2> AtmosphereLights{};
		static bool CastsCloudShadow(const FDirectionalLightSceneProxy* Light)
		{
			if (!Light) return false;
			const auto& Data = Light->GetData();
			return Data.bCastCloudShadows && Data.CloudShadowStrength > 0 && Data.CloudShadowOnSurfaceStrength > 0;
		}
		RENDERER_API auto SelectDirectionalLights(const FSortedLightSetSceneInfo& Lights) -> void;
		auto GetMainDirectionalLight() const -> const FDirectionalLightSceneProxy* { return MainDirectionalLight; }
		size_t NumVisibleLocalLights = 0;
		size_t StandardDeferredStart = 0;
		RENDERER_API void ComputeLightVisibility(std::span<const FLightSceneInfo* const> Lights);
		RENDERER_API void UpdateLocalLightCounts(const FSortedLightSetSceneInfo& SortedLightSet);
		auto GetVisibleLocalLights(const FSortedLightSetSceneInfo& SortedLightSet) const
		{
			return SortedLightSet.GetLocalLights() | std::views::filter([this](const FSortedLightSceneInfo& Entry) {
				return Entry.LightSceneInfo->ShouldRenderLight(*this);
			});
		}
		auto NumStandardDeferredLights() const { return NumVisibleLocalLights - StandardDeferredStart; }
		auto GetStandardDeferredLights(const FSortedLightSetSceneInfo& SortedLightSet) const
		{
			return GetVisibleLocalLights(SortedLightSet) | std::views::drop(StandardDeferredStart);
		}

		FViewUniformBufferRef ViewUniformBuffer;
		auto GetShaderParameters() const -> FViewUniformBufferRef { return ViewUniformBuffer; }

		FMainViewCullingPolicy MainViewCulling;
		FSceneVisibilityResult Visibility;
		std::shared_ptr<FOcclusionFeedback> PendingOcclusion;
		RENDERER_API void FinishOcclusion(ERenderViewResult FamilyResult);
		FMeshDrawCommandPassSet MeshPasses;
		std::vector<FDirectionalShadow> DirectionalShadows;
		FViewLightingUniform Lighting{};
		FRDGBufferSRVRef LocalLights = nullptr;
		FRDGTextureRef AmbientOcclusion = nullptr;
		FSceneViewState* ViewState = nullptr;
		FSceneViewTemporalContext CloudTemporal;
		EContactShadowExecutionRoute ContactShadowRoute = EContactShadowExecutionRoute::None;
		std::vector<std::pair<FRDGPassHandle, EContactShadowExecutionRoute>> ContactPasses;
		FCloudPasses CloudPasses;
		ERenderViewResult SceneResult = ERenderViewResult::Success;
		FSceneColorGraphOutput SceneColorOutput;
		FGBufferGraphOutput GBufferOutput;
	};

} // namespace Durin
