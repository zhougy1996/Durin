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
	enum class ESceneFeaturePurpose : uint8
	{
		None = 0,
		Production = 1 << 0,
		Debug = 1 << 1,
		Qualification = 1 << 2,
		Dependency = 1 << 3,
	};

	constexpr auto operator|(
		ESceneFeaturePurpose Left,
		ESceneFeaturePurpose Right) -> ESceneFeaturePurpose
	{
		return static_cast<ESceneFeaturePurpose>(
			static_cast<uint8>(Left) | static_cast<uint8>(Right));
	}

	struct FSceneFeatureDecision
	{
		ESceneFeaturePurpose Purposes = ESceneFeaturePurpose::None;

		[[nodiscard]] auto IsEnabled() const -> bool
		{
			return Purposes != ESceneFeaturePurpose::None;
		}

		[[nodiscard]] auto HasPurpose(ESceneFeaturePurpose Purpose) const -> bool
		{
			return (static_cast<uint8>(Purposes) & static_cast<uint8>(Purpose)) != 0;
		}
	};

	struct FSceneViewRequirements
	{
		FMainViewCullingPolicy MainViewCulling;
		uint32 LocalLightRecordBudget = DefaultLocalLightRecordBudget;
		bool bForwardLocalLights = false;
		bool bDeferredLocalLights = false;
		FSceneFeatureDecision DirectionalShadow;
		FSceneFeatureDecision Deferred;
	};

	// Frozen during resource preparation, before any culling groups or graph buffers exist.
	enum class EInstanceCullingMode : uint8 { Disabled, Unsupported, ResourcesUnavailable, Enabled };

	// Publishes the complete immutable feature policy for one scene submission.
	struct FSceneFrameFeaturePlan final
	{
		struct FGBuffer final : FSceneFeatureDecision
		{
			// Select before PSO preparation and retain through draw admission and graph binding.
			EGBufferLayout Layout = EGBufferLayout::Default;
			EInstanceCullingMode InstanceCullingMode = EInstanceCullingMode::Disabled;
		};

		struct FAmbientOcclusion final : FSceneFeatureDecision
		{
			EGroundTruthAmbientOcclusionQuality Quality =
				EGroundTruthAmbientOcclusionQuality::FullResolution;
		};

		struct FContactVisibility final : FSceneFeatureDecision
		{
			FContactShadowVisibilityRenderer::FRouteDecision Decision;
		};

		struct FCloudShadow final : FSceneFeatureDecision
		{
			FVolumetricCloudShadowRenderer::FRouteDecision Decision;
		};

		struct FCloudSpatial final : FSceneFeatureDecision
		{
			FVolumetricCloudSpatialRenderer::FRouteDecision Decision;
			bool bTemporalReady = true;
			FVolumetricCloudSpatialRenderer::FExtent Extent;
		};

		FSceneFeatureDecision Deferred;
		FGBuffer GBuffer;
		FAmbientOcclusion AmbientOcclusion;
		FContactVisibility ContactVisibility;
		FCloudShadow CloudShadow;
		FCloudSpatial CloudSpatial;
		FSceneFeatureDecision GBufferDebug;
		FSceneFeatureDecision EditorAssistance;

		[[nodiscard]] auto RequiresProductionDeferred() const -> bool
		{
			return Deferred.HasPurpose(ESceneFeaturePurpose::Production);
		}

		[[nodiscard]] auto RequiresIsolatedDeferred() const -> bool
		{
			return Deferred.HasPurpose(ESceneFeaturePurpose::Debug)
				|| Deferred.HasPurpose(ESceneFeaturePurpose::Qualification);
		}

		[[nodiscard]] auto RequiresDeferredInputs() const -> bool
		{
			return Deferred.IsEnabled() || AmbientOcclusion.IsEnabled();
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
