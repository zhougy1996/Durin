#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/MeshDrawCommandStats.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRenderGraphTypes.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	// Owns all submission-local state and keeps policy, resources, transaction,
	// and observation lifetimes distinct.
	struct FViewInfo final : FSceneView
	{
		struct FLogical final
		{
			FScene* Scene = nullptr;
			FRHITexture* OutputTarget = nullptr;
			FSceneViewRenderOptions Options;
			FRendererQualificationPolicy Qualification;
			FSceneViewRequirements Requirements;
			std::optional<FSceneRenderPlan> PreparedView;
			// Each cascade is joined by its GPUScene consumer. Unconsumed work drains on teardown.
			std::vector<FStaticMeshPreparationWork> PendingShadowCascades;
			RendererEditorAssistance::FPrepared EditorAssistance;
			bool bFamilyOutput = false;
			bool bFirstFamilyView = false;
			uint32 Width = 0;
			uint32 Height = 0;
			bool bPresentOutput = false;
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
			RendererPrivate::FMeshDrawCommandStatsManager MeshDrawCommandStats;
		};

		struct FGraphResources
		{
			std::optional<FRDGTextureHandle> DirectionalShadow;
			std::optional<FRDGTextureHandle> VolumetricCloudBaseDensity;
			std::optional<FRDGTextureHandle> VolumetricCloudDetailDensity;
			std::optional<FRDGTextureHandle> VolumetricCloudWeather;
			std::optional<FRDGTextureHandle> DefaultWhite;
			std::optional<FRDGTextureHandle> DefaultShadowArray;
			FSceneEnvironmentInputs Environment;
		};

		FLogical Logical;
		FResolved Resolved;
		FSceneFrameFeaturePlan Features;
		FTransaction Transaction;
		FObservation Observation;
		FGraphResources GraphResources;
		FSceneColorGraphOutput SceneColorOutput;
		FGBufferGraphOutput GBufferOutput;
		FDeferredLightingGraphOutput DeferredOutput;
		std::optional<TRDGValueHandle<FPostProcessPassResult>> Completion;
	};

} // namespace Durin
