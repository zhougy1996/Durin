#pragma once

#include "CoreMinimal.h"

#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/PostProcessRenderer.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "SceneView.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	struct FDeferredLightingOutputs
	{
		bool bSceneColor = false;
		bool bIsolated = false;

		[[nodiscard]] auto IsEnabled() const -> bool { return bSceneColor || bIsolated; }
	};

	struct FSceneViewRequirements
	{
		FMainViewCullingPolicy MainViewCulling;
		uint32 LocalLightRecordBudget = DefaultLocalLightRecordBudget;
		bool bForwardLocalLights = false;
		bool bDeferredLocalLights = false;
		bool bDirectionalShadow = false;
		FDeferredLightingOutputs Deferred;
	};

	// Frozen during resource preparation, before any culling groups or graph buffers exist.
	enum class EInstanceCullingMode : uint8 { Disabled, Unsupported, ResourcesUnavailable, Enabled };

	// Per-view feature choices finalized during preparation and consumed by the graph.
	struct FSceneFrameFeaturePlan final
	{
		struct FGBuffer final
		{
			bool bEnabled = false;
			// Select before PSO preparation and retain through draw admission and graph binding.
			EGBufferLayout Layout = EGBufferLayout::Default;
			EInstanceCullingMode InstanceCullingMode = EInstanceCullingMode::Disabled;
		};

		struct FAmbientOcclusion final
		{
			bool bEnabled = false;
			EGroundTruthAmbientOcclusionQuality Quality =
				EGroundTruthAmbientOcclusionQuality::FullResolution;
		};

		struct FContactVisibility final
		{
			bool bEnabled = false;
			FContactShadowVisibilityRenderer::FRouteDecision Decision;
		};

		struct FCloudShadow final
		{
			bool bEnabled = false;
			FVolumetricCloudShadowRenderer::FRouteDecision Decision;
		};

		struct FCloudSpatial final
		{
			bool bEnabled = false;
			FVolumetricCloudSpatialRenderer::FRouteDecision Decision;
			bool bTemporalReady = true;
			FVolumetricCloudSpatialRenderer::FExtent Extent;
		};

		FDeferredLightingOutputs Deferred;
		FGBuffer GBuffer;
		FAmbientOcclusion AmbientOcclusion;
		FContactVisibility ContactVisibility;
		FCloudShadow CloudShadow;
		FCloudSpatial CloudSpatial;
		bool bGBufferDebug = false;

		[[nodiscard]] auto RequiresDeferredInputs() const -> bool
		{
			return Deferred.IsEnabled() || AmbientOcclusion.bEnabled;
		}
	};

	struct FResolvedSceneResources
	{
		FPreparedPostProcess PostProcess;
		std::optional<FPreparedWaterSnapshot> WaterSnapshot;
		std::optional<FPreparedWaterReflection> WaterReflection;
		std::shared_ptr<const FPreparedPostProcessMaterial> PostProcessMaterial;
		FResolvedLighting Lighting;
		FResolvedReceiverGeometry Receiver;
		std::optional<FResolvedDirectionalShadow> DirectionalShadow;
		std::optional<FResolvedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
