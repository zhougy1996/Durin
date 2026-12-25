#pragma once

#include "CoreMinimal.h"

#include "GPUScene.h"
#include "RDG/RDGParameters.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "SceneView.h"
#include "Renderers/ViewPreparationMath.h"

namespace Durin
{
	enum class ESceneColorRoute : uint8 { Forward, Deferred };

	constexpr auto GetSceneColorRoute(const FSceneViewModeSettings& Mode) -> ESceneColorRoute
	{
		return Mode.UsesDeferredSceneColor() ? ESceneColorRoute::Deferred : ESceneColorRoute::Forward;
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
		auto GetReceiverPass() const -> RendererPrivate::EMeshPipelinePass
		{
			using P = RendererPrivate::EMeshPipelinePass;
			return UsesDeferredSceneColor() ? P::GBuffer : P::Forward;
		}
	};

	// Feature choices collected for the current view.
	struct FPerViewPipelineState final
	{
		std::optional<EGroundTruthAmbientOcclusionQuality> AmbientOcclusionRequest;
		bool bContactShadows = false;
	};

	struct FResolvedSceneResources
	{
		TRDGUniformBufferRef<FGPUSceneResourceParameters> SceneUniformBuffer;
		FPreparedPostProcess PostProcess;
		FInstanceCullingDrawParams ReceiverInstanceCulling;
		std::optional<EGroundTruthAmbientOcclusionQuality> AmbientOcclusion;
		std::shared_ptr<const FPreparedContactShadow> ContactShadow;
		FPreparedVolumetricCloudPasses VolumetricCloudPasses;
		std::optional<FPreparedWaterSnapshot> WaterSnapshot;
		std::optional<FPreparedWaterReflection> WaterReflection;
		FViewLightingUniform Lighting{};
		FMeshDrawCommandPassSet Receiver;
		std::vector<FResolvedDirectionalShadow> DirectionalShadows;
		std::optional<FResolvedVolumetricCloud> VolumetricCloud;
	};

} // namespace Durin
