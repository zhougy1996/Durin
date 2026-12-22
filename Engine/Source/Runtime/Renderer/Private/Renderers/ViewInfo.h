#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"
#include "SceneInfo.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DeferredLighting.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/PostProcessVisualizeBuffer.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/VolumetricCloudRendering.h"

namespace Durin
{
	class FRHIDrawCounter;
	// Owns all submission-local state and keeps policy, resources, transaction,
	// and observation lifetimes distinct.
	struct FViewInfo final : FSceneView
	{
		struct FLogical final
		{
			FMainViewCullingPolicy MainViewCulling;
			FSceneVisibilityResult Visibility;
			std::optional<FSceneRenderPlan> PreparedView;
			struct FMeshPreparation
			{
				FStaticMeshPreparationCache Cache;
				std::deque<FShadowCasterPacket> Casters;
				uint64 ReceiverStart = 0, ReceiverEnd = 0;
				// Receiver followed by cascades in light order.
				std::vector<FStaticMeshPreparationWork> Work;
				~FMeshPreparation()
				{
					if (Cache.Commands) Cache.Commands->EndSubmission();
				}
			};
			std::unique_ptr<FMeshPreparation> MeshPreparation;
			RendererEditorAssistance::FPrepared EditorAssistance;
		};

		struct FResolved final
		{
			FResolvedSceneResources Scene;
		};

		struct FTransaction final
		{
			FSceneViewTemporalContext Temporal;
			FSceneViewState* ViewState = nullptr;
		};

		struct FObservation final
		{
			FSceneRenderTelemetry Telemetry;
			FSceneColorTiming SceneColorTiming;
			FRHIDrawCounter* DrawCounter = nullptr;
			RendererPrivate::FMeshDrawCommandStatsManager MeshDrawCommandStats;
		};

		struct FGraphResources
		{
			FCloudDensityInputs CloudDensity;
			FRDGBufferSRVRef LocalLights = nullptr;
			FDeferredEnvironmentParameters Environment{};
			FDeferredShadowParameters FallbackShadow{};
			struct FDirectionalVisibility
			{
				FDeferredShadowParameters Shadow{};
				FRHIUniformBufferRange Lighting;
				FRDGTextureSRVRef Contact = nullptr;
				FRDGTextureSRVRef Cloud = nullptr;
				FCloudShadowProjection CloudProjection{};

				bool HasShadow() const { return Shadow.DirectionalShadowTexture && Shadow.DirectionalShadowSampler; }
			};
			std::unordered_map<const FDirectionalLightSceneProxy*, FDirectionalVisibility> DirectionalVisibility;
			auto GetDirectionalVisibility(const FDirectionalLightSceneProxy* Light) const -> const FDirectionalVisibility&
			{
				static const FDirectionalVisibility Empty{};
				const auto It = DirectionalVisibility.find(Light);
				return It != DirectionalVisibility.end() ? It->second : Empty;
			}
			FRHIUniformBufferRange FullscreenLighting;
			TRDGUniformBufferRef<FBasePassUniformParameters> BasePassUniformBuffer;
			FRDGTextureRef DefaultWhite = nullptr;
			FRDGTextureRef DefaultShadowDepth = nullptr;
		};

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

		FLogical Logical;
		FResolved Resolved;
		FPerViewPipelineState PipelineState;
		FTransaction Transaction;
		FObservation Observation;
		FGraphResources GraphResources;
		ERenderViewResult SceneResult = ERenderViewResult::Success;
		FSceneColorGraphOutput SceneColorOutput;
		FGBufferGraphOutput GBufferOutput;
		FDeferredDirectionalLightingPassResources DeferredLightingInputs;
		FVisualizeBufferContext Visualization;
	};

} // namespace Durin
