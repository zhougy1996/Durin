#include "Resources/RendererResources.h"

#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPassProcessor.h"
#include "RenderResourcePreparation.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Scene.h"
#include "UniformBuffer.h"

namespace Durin
{
	FRendererResources::FRendererResources()
		: RDGAllocator(Coordinator)
		, EnvironmentLighting(Retirement)
		, SurfaceMaterials(DefaultTextures)
		, DirectionalShadowRenderer(Coordinator)
		, StaticMeshRenderer(Coordinator, SurfaceMaterials)
		, SkydomeMeshPass(SurfaceMaterials)
		, VolumetricCloudRenderer(FullscreenGeometry)
		, VolumetricCloudShadowRenderer(FullscreenGeometry)
		, EditorAssistanceRenderer(FullscreenGeometry)
	{
	}

	FRendererResources::~FRendererResources() = default;

	auto FRendererResources::GetPreparationConfig_RenderThread(ERHIFeatureLevel FeatureLevel) const -> FSceneRenderPreparationConfig
	{
		CheckRenderingThread();
		if (FeatureLevel > PreparationConfigRenderThread.FeatureLevel) return {};
		auto Config = PreparationConfigRenderThread;
		Config.FeatureLevel = FeatureLevel;
		return Config;
	}

	auto FRendererResources::UpdateSkyLighting_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void
	{
		FPreparedShaderMapScope ShaderScope(true);
		EnvironmentLighting.UpdateScene_RenderThread(Commands, Scene, RDGAllocator, StaticMeshRenderer);
		if (Scene.SkyLighting->bUpdatePending) PendingSkyScenes.insert(&Scene);
		else PendingSkyScenes.erase(&Scene);
	}

	auto FRendererResources::ReleaseDeviceResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		EmptyLocalLights = nullptr;
		DefaultTextures.ReleaseResources_RenderThread();
		EnvironmentLighting.ReleaseResources_RenderThread(FRHICommandListImmediate::Get());
		SurfaceMaterials.ReleaseResources_RenderThread();
		StaticMeshRenderer.ReleaseResources_RenderThread();
		RendererPrivate::FCachedMeshDrawCommandStorage::ReleaseRHIForAllResources();
		FMaterialRenderProxy::ReleaseRHIForAllResources();
		FUniformBuffer::ReleaseRHIForAllResources();
		DirectionalShadowRenderer.ReleaseResources_RenderThread();
		FMaterialShaderMap::ReleaseRHIForAllResources();
		DeferredLighting = {};
		SkydomeMeshPass.ReleaseResources_RenderThread();
		EditorAssistanceRenderer.ReleaseResources_RenderThread();
		PostProcess = {};
		VolumetricCloudRenderer.ReleaseResources_RenderThread();
		VolumetricCloudShadowRenderer.ReleaseResources_RenderThread();
		FullscreenGeometry.ReleaseResources_RenderThread();
		RDGAllocator.Release_RenderThread();
	}

	auto FRendererResources::CompleteViewPreparation(FScene* Scene, const FRenderResourcePreparation& Preparation,
		ERenderResourcePreparationState Result, std::vector<std::shared_ptr<FPipelineState>> Requests) -> void
	{
		if (!Scene)
		{
			Preparation.Retire_RenderThread(ERenderResourcePreparationState::Failed);
			return;
		}
		auto& Owner = PreparationOwners[Scene];
		if (!Owner) Owner = std::make_shared<const uint8>(0);
		Preparation.Complete_RenderThread(Result, std::move(Requests), Owner);
	}

} // namespace Durin
