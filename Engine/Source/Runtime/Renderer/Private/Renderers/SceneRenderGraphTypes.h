#pragma once

#include "CoreMinimal.h"

#include "GPUScene.h"
#include "RDG/RDGParameters.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "SceneView.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	struct FSceneViewRequirements
	{
		FMainViewCullingPolicy MainViewCulling;
		bool bSelectLocalLights = false;
		bool bEvaluateDeferredLocalLights = false;
		bool bDirectionalShadow = false;
		bool bIsolatedDeferred = false;
	};

	// Frozen during resource preparation, before any culling groups or graph buffers exist.
	enum class EInstanceCullingMode : uint8 { Disabled, Unsupported, ResourcesUnavailable, Enabled };

	enum class ESceneColorRoute : uint8 { Forward, Deferred };

	constexpr auto GetSceneColorRoute(const FSceneViewModeSettings& Mode) -> ESceneColorRoute
	{
		return Mode.RenderMode == ERenderMode::Lit && Mode.RasterMode == ERasterMode::Solid
			? ESceneColorRoute::Deferred : ESceneColorRoute::Forward;
	}

	// Output routing and RDG policy shared by the entire view family.
	struct FFamilyPipelineState final
	{
		std::optional<ESceneColorRoute> SceneColorRoute;
		bool bFamilyOutput = false;
		bool bPresentOutput = false;
		bool bEnableAsyncCompute = false;
		bool bEnableTransientAliasing = false;

		auto UsesDeferredSceneColor() const -> bool { return SceneColorRoute == ESceneColorRoute::Deferred; }
	};

	// Feature choices collected for the current view.
	struct FPerViewPipelineState final
	{
		bool bNeedsGBuffer = false;
		std::optional<FAmbientOcclusionPassSettings> AmbientOcclusionRequest;
		std::optional<FContactShadowRequest> ContactShadowRequest;
		bool bGBufferDebug = false;
	};

	struct FResolvedSceneResources
	{
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniformBuffer;
		FWaterPassUniformBufferRef WaterDataUniformBuffer;
		FPreparedPostProcess PostProcess;
		FInstanceCullingDrawParams GBufferInstanceCulling;
		std::optional<uint32> InstanceCullingViewId;
		EInstanceCullingMode GBufferInstanceCullingMode = EInstanceCullingMode::Disabled;
		std::optional<FAmbientOcclusionPassSettings> AmbientOcclusion;
		std::shared_ptr<const FPreparedContactShadow> ContactShadow;
		FPreparedVolumetricCloudPasses VolumetricCloudPasses;
		std::optional<FPreparedWaterSnapshot> WaterSnapshot;
		std::optional<FPreparedWaterReflection> WaterReflection;
		FResolvedLighting Lighting;
		FResolvedReceiverGeometry Receiver;
		std::optional<FResolvedDirectionalShadow> DirectionalShadow;
		std::optional<FResolvedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
