#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/VolumetricCloudRendering.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	class FRHIDrawCounter;
	// Owns all submission-local state and keeps policy, resources, transaction,
	// and observation lifetimes distinct.
	struct FViewInfo final : FSceneView
	{
		struct FLogical final
		{
			FRendererQualificationPolicy Qualification;
			FSceneViewRequirements Requirements;
			const FDirectionalLightSceneProxy* MainDirectionalLight = nullptr;
			std::optional<FSceneRenderPlan> PreparedView;
			// Shared view collection joins the cascade tasks. Unconsumed work drains on teardown.
			std::vector<FStaticMeshPreparationWork> PendingShadowCascades;
			RendererEditorAssistance::FPrepared EditorAssistance;
		};

		struct FResolved final
		{
			FResolvedSceneResources Scene;
			std::shared_ptr<FGPUSceneDynamicContext> GPUSceneDynamicContext;
		};

		struct FTransaction final
		{
			FSceneViewTemporalContext Temporal;
			FSceneViewState* ViewState = nullptr;
		};

		struct FObservation final
		{
			FSceneRenderTelemetry Telemetry;
			FRHIDrawCounter* DrawCounter = nullptr;
			RendererPrivate::FMeshDrawCommandStatsManager MeshDrawCommandStats;
		};

		struct FGraphResources
		{
			FCloudDensityInputs CloudDensity;
			FRDGTextureRef DefaultWhite = nullptr;
			FRDGTextureRef DefaultShadowArray = nullptr;
			FSceneEnvironmentInputs Environment;
		};

		FLogical Logical;
		FResolved Resolved;
		FPerViewPipelineState PipelineState;
		FTransaction Transaction;
		FObservation Observation;
		FGraphResources GraphResources;
		ERenderViewResult SceneResult = ERenderViewResult::Success;
		FSceneColorGraphOutput SceneColorOutput;
		FGBufferGraphOutput GBufferOutput;
		FDeferredLightingGraphOutput DeferredOutput;
	};

} // namespace Durin
