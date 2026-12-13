#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RenderResourcePreparation.h"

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
		auto CompleteViewPreparation(FScene* Scene, const FRenderResourcePreparation& Preparation,
			ERenderResourcePreparationState Result, std::vector<std::shared_ptr<FPipelineState>> Requests) -> void;

		std::unordered_set<FScene*> PendingSkyScenes;
		std::function<void(FGPUTimingQueryRHIRef)> ViewGPUTimingSink;
		// Scene lifetime tokens invalidate observations without retaining requests or
		// their PSOs. Request handles belong to viewports and capture owners.
		std::unordered_map<FScene*, std::shared_ptr<const void>> PreparationOwners;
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
		FSceneViewStateRegistry ViewStates;
	};

	struct FRendererModuleState
	{
		FRendererResources Resources;
		FSceneRenderPreparationConfig PreparationConfigGameThread;
		FMaterialPSORequestManager MaterialPSORequests;
	};
} // namespace Durin
