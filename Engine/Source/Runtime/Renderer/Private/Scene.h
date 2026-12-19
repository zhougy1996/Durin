#pragma once

#include "CoreMinimal.h"
#include "UniformBuffer.h"
#include "Tasks/Task.h"

#include "PrimitiveBounds.h"
#include "RendererAPI.h"
#include "Resources/EnvironmentLightingResources.h"

#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#include "Rendering/SceneInterface.h"

namespace Durin
{
	namespace RendererPrivate { class FCachedMeshDrawCommandStorage; }
	class FScene;
	class FRDGBuilder;
	class FMeshDrawDescriptionCache;
	class FGPUScene;
	class FRendererModule;
	struct FRendererResources;
	class FPrimitiveSceneInfo;
	class FLightSceneInfo;
	class FVolumetricCloudSceneInfo;
	class FLightSceneRegistry;
	class FVolumetricCloudSceneRegistry;
	class FSplineMeshSceneProxy;
	class FStaticMeshSceneProxy;
	class FRHICommandListBase;
	struct FSplineMeshRenderDynamicData;
	struct FRenderResourceGeneration;
	struct FMaterialParameterCollectionLayout;

	struct FVolumetricCloudSceneSnapshot
	{
		FVolumetricCloudSceneProxyDesc Desc;
	};

	class FScene : public FSceneInterface
	{
	public:
		RENDERER_API auto GetRendererModule() const -> IRendererModule* override;
		RENDERER_API auto AddPrimitive(DPrimitiveComponent* Primitive) -> void override;
		RENDERER_API auto RemovePrimitive(DPrimitiveComponent* Primitive) -> void override;
		RENDERER_API auto AddLight(DLightComponent* Light) -> void override;
		RENDERER_API auto RemoveLight(DLightComponent* Light) -> void override;
		RENDERER_API auto AddSkyLight(DSkyLightComponent* SkyLight) -> void override;
		RENDERER_API auto RemoveSkyLight(DSkyLightComponent* SkyLight) -> void override;
		// Preparation may select a pending source; drawing/filtering require it ready.
		RENDERER_API auto GetSkyLight_RenderThread(bool bRequireSourceReady = true) const -> std::shared_ptr<const FSkyLightSceneProxy>;
		RENDERER_API auto AddVolumetricCloud(
			DVolumetricCloudComponent* Cloud
		) -> void override;
		RENDERER_API auto RemoveVolumetricCloud(
			DVolumetricCloudComponent* Cloud
		) -> void override;
		RENDERER_API auto UpdateSkyLighting() -> void override;
		std::shared_ptr<FSkyLightingSceneState> SkyLighting = std::make_shared<FSkyLightingSceneState>();
		auto FindMeshPreparation() -> FMeshDrawDescriptionCache*;
		auto WaitForCacheMeshDrawCommandsTask() -> void;
		RENDERER_API auto FindCachedMeshDrawCommands() -> RendererPrivate::FCachedMeshDrawCommandStorage*;
		RENDERER_API auto GetCachedMeshDrawCommands(FRHICommandListBase& Commands, const FRenderResourceGeneration& Generation)
			-> RendererPrivate::FCachedMeshDrawCommandStorage&;
		std::shared_ptr<FGPUScene> GPUScene;
		// Publish queued primitive changes before any consumer reads the packed scene.
		RENDERER_API auto UpdateAllPrimitiveSceneInfos() -> void;
		auto UpdateAllPrimitiveSceneInfos(FRDGBuilder& Graph, FRendererResources& Resources) -> Tasks::FTask;
		RENDERER_API auto UpdateStaticMeshes() -> std::vector<FPrimitiveSceneInfo*>;
		RENDERER_API auto UpdateStaticDrawListsForMaterials(std::span<FMaterialRenderProxy* const> Materials) -> void override;
		// Missing overrides use defaults. An incompatible or unpublished override fails closed.
		RENDERER_API auto GetParameterCollectionBuffer(const FMaterialParameterCollectionLayout& Required) const
			-> std::optional<FRHIUniformBufferRange>;
		RENDERER_API auto Release() -> void override;
		RENDERER_API auto UpdatePrimitiveTransform(FPrimitiveComponentId PrimitiveId, const FMatrix& Transform) -> void override;
		RENDERER_API auto UpdatePrimitiveVisibility(FPrimitiveComponentId PrimitiveId, bool bVisible) -> void override;
		RENDERER_API auto UpdatePrimitiveCustomData(FPrimitiveComponentId Id, FPrimitiveCustomData Data) -> void override;
		RENDERER_API auto UpdateInstancedStaticMeshInstances(FPrimitiveComponentId Id, FStaticMeshRenderInstances Instances) -> void override;
		RENDERER_API auto UpdatePrimitiveMaterialBinding(FPrimitiveComponentId PrimitiveId, const FMaterialRenderProxyBindingUpdate& Update) -> void override;
		RENDERER_API auto UpdateMaterialParameterCollection(
			std::shared_ptr<const FMaterialParameterCollectionSnapshot> Snapshot) -> void override;
		RENDERER_API auto RemoveMaterialParameterCollection(FGuid CollectionId) -> void override;
		RENDERER_API auto UpdateSplineMeshDynamicData(
			FPrimitiveComponentId PrimitiveId,
			FSplineMeshRenderDynamicData DynamicData
		) -> void override;
		RENDERER_API auto GetActiveVolumetricCloud_RenderThread(
			FVolumetricCloudSceneSnapshot& OutCloud
		) const -> bool;
		RENDERER_API auto GetVolumetricCloudCount_RenderThread() const -> size_t;

		auto GetHitProxyRevision_RenderThread() const -> uint64 { return HitProxyRevision; }
		auto GetOcclusionRevision_RenderThread() const -> uint64 { return OcclusionRevision; }
		auto InvalidateOcclusionHistory_RenderThread() -> void override;
		auto OnStaticMeshGeometryChanged_RenderThread(const FStaticMeshRenderData& Mesh) -> void override;
		auto UpdatePrimitiveOcclusion_RenderThread() -> void;

		auto GetPrimitiveSceneInfos() const -> const std::vector<FPrimitiveSceneInfo*>& { return Primitives; }
		auto GetPrimitiveBounds() const -> std::span<const FPrimitiveBounds> { return PrimitiveBounds; }
		auto GetPrimitiveFlagsCompact() const -> std::span<const FPrimitiveFlagsCompact> { return PrimitiveFlagsCompact; }
		RENDERER_API auto GetLightSceneInfos() const -> std::span<FLightSceneInfo* const>;
		RENDERER_API auto GetActiveVolumetricCloudSceneInfo_RenderThread() const
			-> const FVolumetricCloudSceneInfo*;

	private:
		RENDERER_API explicit FScene(FRendererModule* InRenderer = nullptr,
			ERHIFeatureLevel FeatureLevel = FSceneInterface::GetDefaultFeatureLevel());
		FRendererModule* Renderer = nullptr;
		TRefCountPtr<FMaterialRenderProxy> DefaultMaterial;
		RENDERER_API auto GetRendererResources() const -> FRendererResources&;
		uint64 HitProxyRevision = 1;
		uint64 OcclusionRevision = 1;
		// Entries appended after this prefix are evaluated together on the next HZB request.
		size_t NumOcclusionFlagsReady = 0;
		RENDERER_API ~FScene() override;

		enum class ELifecycleState : uint8
		{
			Active,
			Releasing,
			Released
		};

		RENDERER_API auto AddPrimitiveProxy(FPrimitiveComponentId PrimitiveId, std::unique_ptr<FPrimitiveSceneProxy> Proxy, const FMatrix& Transform, bool bVisible) -> void;
		RENDERER_API auto RemovePrimitiveProxy(FPrimitiveComponentId PrimitiveId) -> void;
		RENDERER_API auto TryAddLightProxy(std::unique_ptr<FLightSceneProxy> Proxy) -> bool;
		RENDERER_API auto TryRemoveLightProxy(FLightSceneProxy* Proxy) -> bool;
		RENDERER_API auto TryAddVolumetricCloudProxy(
			std::unique_ptr<FVolumetricCloudSceneProxy> Proxy
		) -> bool;
		RENDERER_API auto TryRemoveVolumetricCloudProxy(
			FVolumetricCloudSceneProxy* Proxy
		) -> bool;

		auto RequireActive(std::string_view Operation) const -> void;
		auto IsEmpty_RenderThread() const -> bool;
		RENDERER_API static auto DestroyScene(FSceneInterface* Scene) -> void;
		static auto GetActiveSceneCount() -> size_t;
		static auto GetAllocatedSceneCount() -> size_t;
		auto Clear_RenderThread() -> void;
		auto AttachPrimitive(FPrimitiveSceneInfo& Info) -> void;
		auto CheckPrimitiveArrays() const -> void;
		auto DetachPrimitive(FPrimitiveSceneInfo& Info) -> void;
		auto InvalidateMeshPreparation() -> void;
		std::shared_ptr<RendererPrivate::FCachedMeshDrawCommandStorage> CachedDrawLists;
		std::unordered_map<FPrimitiveComponentId, std::unique_ptr<FPrimitiveSceneInfo>, FPrimitiveComponentIdHash> PrimitiveInfosById;
		std::vector<FPrimitiveSceneInfo*> AddedPrimitives;
		std::vector<std::unique_ptr<FPrimitiveSceneInfo>> RemovedPrimitives;
		std::vector<std::pair<FPrimitiveSceneInfo*, FMatrix>> UpdatedTransforms;
		std::vector<FPrimitiveSceneInfo*> Primitives;
		std::vector<FPrimitiveBounds> PrimitiveBounds;
		std::vector<FPrimitiveFlagsCompact> PrimitiveFlagsCompact;
		std::unique_ptr<FLightSceneRegistry> Lights;
		std::unique_ptr<FVolumetricCloudSceneRegistry> VolumetricClouds;
		std::unordered_map<const FSkyLightSceneProxy*, std::shared_ptr<const FSkyLightSceneProxy>> SkyLights;
		struct FSceneCollection
		{
			std::shared_ptr<const FMaterialParameterCollectionSnapshot> Snapshot;
			std::shared_ptr<FUniformBuffer> Uniform;
			bool bDirty = true;
		};
		auto InvalidateCollectionBindings(FGuid CollectionId) -> void;
		void UpdateSceneUniformBuffers(FRHICommandListBase& Commands, uint64 Device);
		std::optional<uint64> UniformDevice;
		bool bCollectionsDirty = false;
		std::unordered_map<FGuid, FSceneCollection> MaterialParameterCollections;
		std::atomic<ELifecycleState> LifecycleState{ELifecycleState::Active};

		friend class FPrimitiveSceneInfo;
		std::vector<FPrimitiveSceneInfo*> PrimitivesNeedingStaticMeshUpdate;
		friend class FRendererModule;
		friend class FSceneInterfaceTestAccess;
	};
} // namespace Durin
