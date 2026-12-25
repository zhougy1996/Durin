#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/CachedMeshDrawCommandInfo.h"
#include "Renderers/MeshDrawCommandMetadata.h"
#include "Renderers/MeshPipelineDescription.h"
#include "GPUScene.h"

#include "Rendering/PrimitiveComponentId.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/VolumetricCloudSceneProxy.h"

namespace Durin
{
	namespace RendererPrivate { class FCachedPassMeshDrawListContextDeferred; struct FCachedCommandTestAccess; }
	class FScene;
	struct FViewInfo;
	class FSplineMeshSceneProxy;
	struct FSplineMeshRenderDynamicData;

	class FPrimitiveSceneInfo;
	enum class EMeshCommandCacheEligibility : uint8
	{
		Eligible, ElementCount, ViewDependent, ExternalBinding, UnstableGeometry, UnsupportedFactory, UnsupportedAddress
	};

	RENDERER_API auto SupportsCachingMeshDrawCommands(const FMeshBatch& Mesh) -> EMeshCommandCacheEligibility;

	struct FStaticMeshBatch : FMeshBatch
	{
		FStaticMeshBatch(const FMeshBatch& MeshBatch, const FMaterialRenderProxy* Material)
			: FMeshBatch(MeshBatch), RequestedMaterial(Material) {}
		const FMaterialRenderProxy* RequestedMaterial;
		EMeshCommandCacheEligibility CacheEligibility = EMeshCommandCacheEligibility::UnstableGeometry;
		auto IsCacheEligible() const -> bool { return CacheEligibility == EMeshCommandCacheEligibility::Eligible; }
		mutable std::shared_ptr<const FStaticMeshBatchInputs> MaterialInputs;
		auto CaptureMeshBatch(const FPrimitiveSceneInfo& SceneInfo, FStaticMeshBatchCaptureContext& Capture) const -> FMeshBatch;
		auto CaptureMaterialInputs(FStaticMeshBatchCaptureContext& Context) const -> std::shared_ptr<const FStaticMeshBatchInputs>;
	};

	struct FStaticMeshBatchRelevance
	{
		uint64 CommandInfosMask = 0;
		uint32 CommandInfosBase = 0;
		RendererPrivate::FMeshDrawCommandMetadata Metadata;
		uint32 Triangles = 0;
		uint64 SectionId = 0;
		std::optional<FVector3> LocalSortCenter;
		bool bSky = false;
		bool bWater = false;
		bool bLit = false;
		auto RequiresIndividualRows(const FMeshBatch& Mesh) const -> bool
		{
			return Mesh.bFetchInstanceCountFromScene && (bWater || Metadata.BasePass == EMeshBasePass::Translucent
				|| !Mesh.GeometryRecord->GetElements()[Mesh.SegmentIndex].SupportsSceneInstanceRange());
		}

		auto CanCache(const FStaticMeshBatch& Mesh) const -> bool
		{
			return Mesh.IsCacheEligible() && !RequiresIndividualRows(Mesh);
		}

		auto GetCommandInfoOffset(uint64 PassBit) const -> int32
		{
			return static_cast<int32>(CommandInfosBase + std::popcount(CommandInfosMask & (PassBit - 1)));
		}

		auto GetStaticMeshCommandInfoIndex(RendererPrivate::EMeshPipelinePass Pass) const -> int32
		{
			const auto Bit = RendererPrivate::MeshPassMask(Pass);
			return (CommandInfosMask & Bit) ? GetCommandInfoOffset(Bit) : INDEX_NONE;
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
			std::shared_ptr<FPrimitiveSceneProxy> InProxy,
			const FMatrix& InTransform, FScene* InScene = nullptr);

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
		RENDERER_API auto RemoveCachedMeshDrawCommands() -> void;
		RENDERER_API auto GetSceneInfoRef() const -> FPrimitiveSceneInfoRef;
		auto GetStaticMeshes() const -> const std::shared_ptr<const FStaticMeshBatchList>& { return StaticMeshes; }
		auto GetKind() const -> EPrimitiveSceneProxyKind { return Kind; }
		auto GetLocalBounds() const -> const FBox& { return LocalBounds; }
		auto GetWorldBounds() const -> const FBox& { return WorldBounds; }
		auto GetOcclusionBounds() const -> const FBox& { return WorldBounds; }
		auto IsVisible() const -> bool { return bVisible; }
		auto GetProxy() const -> FPrimitiveSceneProxy& { return *Proxy; }
		RENDERER_API auto GetSplineMeshProxy() const -> FSplineMeshSceneProxy&;
		RENDERER_API auto SetTransform(const FMatrix& InTransform) -> void;
		RENDERER_API auto SetVisible(bool bInVisible) -> void;
		auto RefreshBounds() -> void
		{
			LocalBounds = Proxy->GetLocalBounds();
			UpdateWorldBounds();
		}
		RENDERER_API auto UpdateSplineMeshDynamicData(
			FSplineMeshRenderDynamicData DynamicData) -> bool;

	private:
		friend class FScene;
		friend class RendererPrivate::FCachedPassMeshDrawListContextDeferred;
		friend struct RendererPrivate::FCachedCommandTestAccess;
		RENDERER_API auto PrepareStaticMeshCommandInfos(std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void;
		auto ReleaseCachedMeshDrawCommands() -> void;
		auto RequestStaticMeshUpdate() -> void;
		RENDERER_API auto DetachFromScene() -> void;
		std::vector<FStaticMeshBatchRelevance> StaticMeshRelevances;
		std::vector<RendererPrivate::FCachedMeshDrawCommandInfo> StaticMeshCommandInfos;
		FScene* Scene = nullptr;
		auto UpdateWorldBounds() -> void;
		// Dense scene order is independent of persistent GPUScene identity.
		int32 PackedIndex = INDEX_NONE;
		std::shared_ptr<const FStaticMeshBatchList> StaticMeshes;
		int32 StaticMeshUpdateIndex = INDEX_NONE;
		uint64 StaticMeshCommandRevision = 0;
		int32 TransformUpdateIndex = INDEX_NONE;
		bool bNeedsStaticMeshResubmission = false;
		FPrimitiveComponentId Id = InvalidPrimitiveComponentId;
		std::shared_ptr<FPrimitiveSceneProxy> Proxy;
		EPrimitiveSceneProxyKind Kind = EPrimitiveSceneProxyKind::StaticMesh;
		FBox LocalBounds;
		FBox WorldBounds;
		bool bVisible = true;
	};

	// Owns one light proxy plus Renderer-derived family membership and bounds.
	class FLightSceneInfo final
	{
	public:
		RENDERER_API explicit FLightSceneInfo(
			std::shared_ptr<FLightSceneProxy> InProxy, uint32 InSceneIndex);
		RENDERER_API ~FLightSceneInfo();

		auto GetSceneIndex() const -> uint32 { return SceneIndex; }
		RENDERER_API auto ShouldRenderLight(const FViewInfo& View) const -> bool;
		auto GetId() const -> FLightComponentId { return Proxy->GetDesc().Id; }
		auto GetKind() const -> ELightSceneProxyKind { return Kind; }
		auto GetBoundingSphere() const -> const FVector4& { return BoundingSphere; }
		auto GetSpotCone() const -> const FVector4f& { return SpotCone; }
		auto GetProxy() const -> const FLightSceneProxy& { return *Proxy; }
		RENDERER_API auto GetDirectionalProxy() const -> const FDirectionalLightSceneProxy&;
		RENDERER_API auto GetPointProxy() const -> const FPointLightSceneProxy&;
		RENDERER_API auto GetSpotProxy() const -> const FSpotLightSceneProxy&;

	private:
		friend class FLightSceneRegistry;
		// Valid for the current scene layout. Component identity survives swap removal.
		uint32 SceneIndex;
		std::shared_ptr<FLightSceneProxy> Proxy;
		ELightSceneProxyKind Kind = ELightSceneProxyKind::Directional;
		FVector4 BoundingSphere{0}; // World-space center and radius.
		FVector4f SpotCone{0};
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
