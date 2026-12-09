#pragma once

#include "CoreMinimal.h"

#include "Components/MeshComponent.h"

#include "StaticMeshComponent.gen.h"

namespace Durin
{
	class DStaticMesh;
	class DMaterialInterface;
	class DBodySetup;
	struct FStaticMeshRenderData;

	// Binds a static mesh and per-slot materials to a render-scene primitive.
	DCLASS()
	class DStaticMeshComponent : public DMeshComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DStaticMeshComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API virtual auto SetStaticMesh(DStaticMesh* InStaticMesh) -> void;
		ENGINE_API auto GetStaticMesh() const -> DStaticMesh*;
		// Refreshes render and physics consumers after transactional reference replacement.
		ENGINE_API auto RefreshReloadedAssetBindings() -> void;
		ENGINE_API auto GetBodySetup() const -> DBodySetup*;
		ENGINE_API auto PopulateCollisionGeometry(FPhysicsBodyDesc& Desc) const -> bool override;
		ENGINE_API auto GetNumMaterials() const -> uint32 override;
		ENGINE_API auto GetMaterialIndex(FName SlotName) const -> std::optional<uint32> override;
		ENGINE_API auto GetDefaultMaterial(uint32 SlotIndex) const -> DMaterialInterface* override;
		ENGINE_API auto CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy> override;
		ENGINE_API auto CollectPSOPrecacheData(const FPSOPrecacheParams& Params, FComponentPSOPrecacheParamsList& OutParams) -> void override;
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

	protected:
		ENGINE_API virtual auto CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
			std::vector<FMaterialRenderProxyRef> MaterialProxies) -> std::unique_ptr<FPrimitiveSceneProxy>;

	private:
		friend class FStaticMeshRenderStateRecreateContext;

		ENGINE_API auto GetCollisionStateRevision() const -> uint64 override;
		auto HandleStaticMeshRenderDataChanged(DStaticMesh* ChangedMesh) -> void;
		auto HandleStaticMeshCollisionDataChanged(DStaticMesh* ChangedMesh) -> void;

		DPROPERTY(Category = "Static Mesh", Edit)
		TObjectPtr<DStaticMesh> StaticMesh;

		friend class DStaticMesh;
	};
}
