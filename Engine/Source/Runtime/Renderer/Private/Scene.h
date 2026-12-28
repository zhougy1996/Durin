#pragma once

#include "CoreMinimal.h"
#include "UniformBuffer.h"
#include "Tasks/Task.h"

#include "PrimitiveBounds.h"
#include "RendererAPI.h"
#include "Renderers/CachedMeshDrawCommands.h"
#include "Resources/EnvironmentLightingResources.h"

#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#include "Rendering/SceneInterface.h"

namespace Durin
{
	namespace RendererPrivate { class FCachedPassMeshDrawListContextDeferred; }
	struct FStaticMeshBatchList;
	class FScene;
	class FRDGBuilder;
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
	struct FSceneRenderPreparationConfig;
	struct FMaterialParameterCollectionLayout;

	struct FVolumetricCloudSceneSnapshot
	{
		FVolumetricCloudSceneProxyDesc Desc;
	};

	class FScene : public FSceneInterface
	{
	public:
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
		RENDERER_API auto UpdateEnvironmentLighting() -> void override;
		RENDERER_API auto UpdateReflectionCapture(const FReflectionCaptureProxy* Previous,
			std::shared_ptr<const FReflectionCaptureProxy> Next) -> void override;
		std::shared_ptr<FEnvironmentLightingSceneState> EnvironmentLighting = std::make_shared<FEnvironmentLightingSceneState>();
		RENDERER_API auto WaitForCacheMeshDrawCommandsTask() -> void;
		RENDERER_API auto CacheMeshDrawCommands(FRDGBuilder& Graph, std::span<FPrimitiveSceneInfo* const> Dirty,
			const FSceneRenderPreparationConfig& Config, std::span<const Tasks::FTask> Prerequisites = {}) -> Tasks::FTask;
		RENDERER_API auto ResetCachedMeshDrawCommands() -> void;
		// Visibility readers depend on the cache task and must never join it here.
		// Borrowed until the next scene mutation. Reacquire even if the command index is reused.
		RENDERER_API auto SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
			uint32 MeshIndex, RendererPrivate::EMeshPipelinePass Pass) const
			-> RendererPrivate::FSelectedStaticCommand;
		auto GetCachedMeshDrawCommandRemovalSerial() const -> uint64 { return CachedCommandRemovalSerial; }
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
		RENDERER_API auto UpdatePrimitiveInstances(FPrimitiveComponentId Id, FInstanceUpdateChangeSet Changes) -> void override;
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

		auto GetOcclusionRevision_RenderThread() const -> uint64 { return OcclusionRevision; }
		auto InvalidateOcclusionHistory_RenderThread() -> void override;
		auto OnStaticMeshGeometryChanged_RenderThread(const FStaticMeshRenderData& Mesh) -> void override;
		auto UpdatePrimitiveOcclusion_RenderThread() -> void;

		auto GetPrimitiveSceneInfos() const -> const std::vector<FPrimitiveSceneInfo*>& { return Primitives; }
		auto GetPrimitiveBounds() const -> const std::vector<FPrimitiveBounds>& { return PrimitiveBounds; }
		auto GetPrimitiveFlagsCompact() const -> const std::vector<FPrimitiveFlagsCompact>& { return PrimitiveFlagsCompact; }
		RENDERER_API auto GetLightSceneInfos() const -> const std::vector<FLightSceneInfo*>&;
		RENDERER_API auto GetActiveVolumetricCloudSceneInfo_RenderThread() const
			-> const FVolumetricCloudSceneInfo*;

	private:
		RENDERER_API explicit FScene(FRendererModule* InRenderer = nullptr,
			ERHIFeatureLevel FeatureLevel = FSceneInterface::GetDefaultFeatureLevel());
		FRendererModule* Renderer = nullptr;
		FMaterialRenderProxy* DefaultMaterial = nullptr;
		RENDERER_API auto GetRendererResources() const -> FRendererResources&;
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
		auto UnregisterPrimitiveScene() -> void;
		auto DetachPrimitive(FPrimitiveSceneInfo& Info) -> void;
		static auto InvalidateAllCachedMeshDrawCommands() -> void;
		friend class RendererPrivate::FCachedPassMeshDrawListContextDeferred;
		std::array<RendererPrivate::FCachedPassMeshDrawList, RendererPrivate::MeshPassSlotCount> CachedDrawLists;
		std::array<RendererPrivate::FStateBucketMap, RendererPrivate::MeshPassSlotCount> CachedMeshDrawCommandStateBuckets;
		uint64 CachedCommandRemovalSerial = 0;
		Tasks::FTask CacheMeshDrawCommandsTask;
		bool bNeedsStaticMeshElementUpdate = false;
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
		auto InvalidateDefaultCollectionBindings(FGuid CollectionId) -> void;
		auto InvalidateCollectionBindings(FGuid CollectionId) -> void;
		void UpdateSceneUniformBuffers(FRHICommandListBase& Commands);
		bool bCollectionsDirty = false;
		std::unordered_map<FGuid, FSceneCollection> MaterialParameterCollections;
		std::atomic<ELifecycleState> LifecycleState{ELifecycleState::Active};

		friend class FPrimitiveSceneInfo;
		std::vector<FPrimitiveSceneInfo*> PrimitivesNeedingStaticMeshUpdate;
		friend class FRendererModule;
		friend class FSceneInterfaceTestAccess;
	};
} // namespace Durin
