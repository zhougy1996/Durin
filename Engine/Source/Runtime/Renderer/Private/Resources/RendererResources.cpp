#include "Resources/RendererResources.h"

#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/MeshPassProcessor.h"
#include "RenderResourcePreparation.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Scene.h"
#include "DynamicRHI.h"
#include "RDG/RDG.h"
#include "Rendering/WaterSceneData.h"
#include "UniformBuffer.h"

namespace Durin
{
	FRendererResources::FRendererResources()
		: RDGAllocator(Coordinator)
		, EnvironmentLighting(Retirement)
		, SurfaceMaterials(DefaultTextures)
		, DirectionalShadowRenderer(Coordinator)
		, StaticMeshRenderer(Coordinator, SurfaceMaterials)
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

	auto FRendererResources::InitializeDefaultResources_RenderThread(FRHICommandListImmediate& Commands) -> void
	{
		DefaultTextures.Initialize_RenderThread(Commands);
		const auto CreateDefaultBuffer = [&](const char* Name, const auto& Value) {
			auto Desc = FRHIBufferCreateDesc::Create(Name, sizeof(Value), sizeof(Value),
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::Static);
			Desc.InitialData = {&Value, sizeof(Value)};
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			require(Buffer);
			return Buffer;
		};
		EmptyLocalLights = CreateDefaultBuffer("Scene.EmptyLocalLights", FForwardLocalLightUniform{});
		// The first float4 holds the water body count.
		EmptyWaterData = CreateDefaultBuffer("Scene.EmptyWaterData", FVector4f(0.f));
	}

	auto FRendererResources::GetWaterData(FRDGBuilder& Graph, const FScene* Scene) const -> FRDGBufferSRVRef
	{
		const auto Data = Scene ? Scene->GetWaterData_RenderThread() : nullptr;
		const bool bHasWater = Data && Data->GetBuffer();
		const auto& Buffer = bHasWater ? Data->GetBuffer() : EmptyWaterData;
		if (!Buffer) return nullptr;
		const auto External = Graph.RegisterExternalBuffer(Buffer, bHasWater ? "Scene.WaterData" : "Scene.EmptyWaterData",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		return Graph.CreateSRV(External, 0, Buffer->GetSize());
	}

	auto FRendererResources::UpdateSkyLighting_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void
	{
		FPreparedShaderMapScope ShaderScope(true);
		EnvironmentLighting.UpdateScene_RenderThread(Commands, Scene, *this);
		if (Scene.SkyLighting->bUpdatePending) PendingSkyScenes.insert(&Scene);
		else PendingSkyScenes.erase(&Scene);
	}

	auto FRendererResources::ReleaseDeviceResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		EmptyLocalLights = nullptr;
		EmptyWaterData = nullptr;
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
