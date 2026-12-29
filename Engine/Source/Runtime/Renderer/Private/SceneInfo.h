#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"

#include "RendererAPI.h"
#include "Renderers/CachedMeshDrawCommandInfo.h"
#include "Renderers/MeshPassTypes.h"
#include "GPUScene.h"

#include "StaticMesh/StaticMeshLODSelection.h"
#include "Rendering/PrimitiveComponentId.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/VolumetricCloudSceneProxy.h"

namespace Durin
{
	namespace RendererPrivate
	{
		class FCachedPassMeshDrawListContextDeferred;
	}
	class FScene;
	struct FPrimitiveLevelVisibility;
	class FRHICommandListBase;
	class FMaterial;
	class FSplineMeshSceneProxy;
	struct FSplineMeshRenderDynamicData;

	class FPrimitiveSceneInfo;
	struct FStaticMeshBatch : FMeshBatch
	{
		explicit FStaticMeshBatch(const FMeshBatch& MeshBatch);
		bool bCacheEligible = false;
		auto IsCacheEligible() const -> bool { return bCacheEligible; }
		auto CaptureMeshBatch(const FPrimitiveSceneInfo& SceneInfo) const -> FMeshBatch;
	};

	struct FStaticMeshBatchRelevance
	{
		uint64 CommandInfosMask = 0;
		uint32 CommandInfosBase = 0;
		EMeshBasePass BasePass = EMeshBasePass::Opaque;
		uint32 Triangles = 0;
		uint64 SectionId = 0;
		std::optional<FVector3> LocalSortCenter;
		bool bSky = false;
		bool bWater = false;
		bool bLit = false;
		bool bRequiresIndividualRows = false;

		auto CanCache(const FStaticMeshBatch& Mesh) const -> bool
		{
			return Mesh.IsCacheEligible() && !bRequiresIndividualRows;
		}

		auto GetStaticMeshCommandInfoIndex(RendererPrivate::EMeshPipelinePass Pass) const -> int32
		{
			const auto Bit = RendererPrivate::MeshPassMask(Pass);
			if (!(CommandInfosMask & Bit)) return INDEX_NONE;
			return static_cast<int32>(CommandInfosBase + std::popcount(CommandInfosMask & (Bit - 1)));
		}
	};

	struct FStaticMeshBatchList
	{
		struct FSectionRange { uint32 LOD, First, Count; };
		std::vector<FSectionRange> Sections;
		FMeshLODSelectionSnapshot LODs;
		std::vector<FStaticMeshBatch> Meshes;
	};

	// Owns one primitive proxy and its renderer-managed bounds.
	class FPrimitiveSceneInfo final
	{
	public:
		RENDERER_API FPrimitiveSceneInfo(
			FPrimitiveComponentId InId,
			std::unique_ptr<FPrimitiveSceneProxy> InProxy, bool bInVisible, FPrimitiveLevelVisibility LevelVisibility);

		RENDERER_API ~FPrimitiveSceneInfo();
		RENDERER_API auto AddStaticMeshes() -> void;
		RENDERER_API auto BeginDeferredUpdateStaticMeshes() -> void;
		auto GetScene() const -> FScene* { return Scene; }
		auto GetId() const -> FPrimitiveComponentId { return Id; }
		auto GetIndex() const -> int32 { return PackedIndex; }
		auto IsIndexValid() const -> bool { return PackedIndex != INDEX_NONE; }
		auto GetPersistentIndex() const -> FPersistentPrimitiveIndex { return GPUSceneHandle.PersistentPrimitiveIndex; }
		RENDERER_API auto RequestGPUSceneUpdate(EGPUSceneDirtyState Dirty) -> void;
		FGPUScenePrimitiveHandle GPUSceneHandle;
		uint32 InstanceSceneDataOffset = INDEX_NONE_U32;
		uint32 NumInstanceSceneDataEntries = 0;
		bool bHasInactiveInstances = false;
		// Nonzero only for a complete, drawable range with one winding.
		int8 DenseInstanceWinding = 0;
		std::shared_ptr<const FMeshInstanceGroups> InstanceGroups;
		// A sign selects either the full allocation or an immutable subset of its relative rows.
		auto GetInstanceRangeCount(int8 Winding) const -> uint32
		{
			if (!Winding) return 0;
			if (DenseInstanceWinding == Winding) return NumInstanceSceneDataEntries;
			return InstanceGroups ? (*InstanceGroups)[Winding < 0].NumInstances : 0;
		}
		auto GetStaticMeshRelevance(uint32 Index) const -> const FStaticMeshBatchRelevance& { return StaticMeshRelevances.at(Index); }
		auto GetStaticMeshCommandRevision() const -> uint64 { return StaticMeshCommandRevision; }
		RENDERER_API auto GetSceneInfoRef() const -> FPrimitiveSceneInfoRef;
		auto GetMeshWinding(const FMeshBatch& Mesh) const -> int8
		{
			return Mesh.bFetchInstanceCountFromScene ? Mesh.Winding : Proxy->GetWinding();
		}
		auto GetMeshDeformation(const FMeshBatch& Mesh) const -> FMeshDeformationRasterState;
		auto GetStaticMeshes() const -> const std::shared_ptr<const FStaticMeshBatchList>& { return StaticMeshes; }
		auto GetKind() const -> EPrimitiveSceneProxyKind { return Kind; }
		auto GetLocalBounds() const -> const FBox& { return LocalBounds; }
		auto GetWorldBounds() const -> const FBox& { return WorldBounds; }
		auto GetOcclusionBounds() const -> const FBox& { return WorldBounds; }
		auto IsVisible() const -> bool { return bPrimitiveVisible && bLevelVisible; }
		auto GetProxy() const -> FPrimitiveSceneProxy& { return *Proxy; }
		RENDERER_API auto GetSplineMeshProxy() const -> FSplineMeshSceneProxy&;
		RENDERER_API auto SetTransform(const FMatrix& InTransform) -> void;
		auto RefreshBounds() -> void
		{
			LocalBounds = Proxy->GetLocalBounds();
			UpdateWorldBounds();
		}
		RENDERER_API auto UpdateSplineMeshDynamicData(
			FSplineMeshRenderDynamicData DynamicData) -> bool;

	private:
		friend class FScene;
		friend class FScenePrimitiveUpdates;
		friend class RendererPrivate::FCachedPassMeshDrawListContextDeferred;
		auto RemoveCachedMeshDrawCommands() -> void;
		auto RequestStaticMeshUpdate() -> void;
		auto CreateRenderResources(FScene& InScene, FRHICommandListBase& Commands, const FMatrix& Transform) -> void;
		auto ReleaseRenderResources() -> void;
		std::vector<FStaticMeshBatchRelevance> StaticMeshRelevances;
		std::vector<RendererPrivate::FCachedMeshDrawCommandInfo> StaticMeshCommandInfos;
		// Bound only between render-thread resource creation and release.
		FScene* Scene = nullptr;
		auto UpdateWorldBounds() -> void;
		auto SetPrimitiveVisible(bool bInVisible) -> void;
		auto SetLevelVisible(bool bInVisible) -> void;
		auto RefreshVisibility() -> void;
		// Dense scene order is independent of persistent GPUScene identity.
		int32 PackedIndex = INDEX_NONE;
		// Membership outlives render resource release until scene publication.
		int32 LevelMemberIndex = INDEX_NONE;
		const FObjectKey LevelKey;
		std::shared_ptr<const FStaticMeshBatchList> StaticMeshes;
		int32 StaticMeshUpdateIndex = INDEX_NONE;
		uint64 StaticMeshCommandRevision = 0;
		int32 UpdateIndex = INDEX_NONE;
		bool bNeedsStaticMeshResubmission = false;
		FPrimitiveComponentId Id = InvalidPrimitiveComponentId;
		std::unique_ptr<FPrimitiveSceneProxy> Proxy;
		EPrimitiveSceneProxyKind Kind = EPrimitiveSceneProxyKind::StaticMesh;
		FBox LocalBounds;
		FBox WorldBounds;
		bool bPrimitiveVisible;
		bool bLevelVisible;
	};

	// Owns one attached cloud candidate and its proxy-to-scene association.
	class FVolumetricCloudSceneInfo final
	{
	public:
		RENDERER_API explicit FVolumetricCloudSceneInfo(
			std::shared_ptr<FVolumetricCloudSceneProxy> InProxy);
		RENDERER_API ~FVolumetricCloudSceneInfo();

		auto GetProxy() const -> const FVolumetricCloudSceneProxy& { return *Proxy; }

	private:
		std::shared_ptr<FVolumetricCloudSceneProxy> Proxy;
	};
}
