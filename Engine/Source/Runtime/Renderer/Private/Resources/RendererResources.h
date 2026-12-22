#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"

#include "Renderers/StaticMeshRenderPreparation.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Resources/DeferredLightingResources.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/SceneViewState.h"
#include "PSOPrecacheMaterial.h"
#include "Resources/DefaultTextureResources.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Resources/RendererResourceRetirement.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Renderers/SurfaceMaterial.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/RendererRDGAllocator.h"
#include "IRendererModule.h"
#include "RendererAPI.h"

namespace Durin
{
	class FScene;

	// Shared across view families. The module creates and releases these resources.
	struct FRendererResources final
	{
		RENDERER_API FRendererResources();
		RENDERER_API ~FRendererResources();
		FRendererResources(const FRendererResources&) = delete;
		auto operator=(const FRendererResources&) -> FRendererResources& = delete;

		auto ReleaseDeviceResources_RenderThread() -> void;
		auto InitializeDefaultResources_RenderThread(FRHICommandListImmediate& Commands) -> void;
		auto GetWaterData(FRDGBuilder& Graph, const FScene* Scene) const -> FRDGBufferSRVRef;
		auto UpdateSkyLighting_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void;
		auto GetPreparationConfig_RenderThread(ERHIFeatureLevel FeatureLevel) const -> FSceneRenderPreparationConfig;
		std::unordered_set<FScene*> PendingSkyScenes;
		std::function<void(FGPUTimingQueryRHIRef)> ViewGPUTimingSink;
		FSceneRenderPreparationConfig PreparationConfigRenderThread;
		FRendererResourceCoordinator Coordinator;
		FRendererRDGAllocator RDGAllocator;
		FDefaultTextureResources DefaultTextures;
		FBufferRHIRef EmptyLocalLights;
		FBufferRHIRef EmptyWaterData;
		FRendererResourceRetirementQueue Retirement;
		FEnvironmentLightingResources EnvironmentLighting;
		RendererPrivate::FSurfaceMaterialResources SurfaceMaterials;
		FFullscreenGeometryResources FullscreenGeometry;
		FDirectionalShadowRenderer DirectionalShadowRenderer;
		FDeferredLightingResources DeferredLighting;
		FStaticMeshRenderer StaticMeshRenderer;
		FPostProcessResources PostProcess;
		FVolumetricCloudRenderer VolumetricCloudRenderer;
		FVolumetricCloudShadowRenderer VolumetricCloudShadowRenderer;
		FEditorAssistanceRenderer EditorAssistanceRenderer;
		void InvalidateViewStates_RenderThread(ESceneViewDiscontinuity Cause);
		// Enumeration only. A draw borrows its state directly.
		std::unordered_set<FSceneViewState*> ViewStates;
	};

	struct FRendererModuleState
	{
		FRendererResources Resources;
		std::unordered_set<FSceneViewState*> LiveViewStates;
		FSceneRenderPreparationConfig PreparationConfigGameThread;
		FMaterialPSORequestManager MaterialPSORequests;
	};
} // namespace Durin
