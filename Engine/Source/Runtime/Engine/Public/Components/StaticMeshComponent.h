#pragma once

#include "CoreMinimal.h"

#include "Components/MeshComponent.h"
#include "Math/Box.h"

#include "StaticMeshComponent.gen.h"

namespace Durin
{
	class DStaticMesh;
	class DMaterialInterface;
	class DBodySetup;
	struct FStaticMeshRenderData;
	enum class EBodySetupChange : uint8;

	// Binds a static mesh and per-slot materials to a render-scene primitive.
	DCLASS()
	class DStaticMeshComponent : public DMeshComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DStaticMeshComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API virtual auto SetStaticMesh(DStaticMesh* InStaticMesh) -> void;
		ENGINE_API auto GetStaticMesh() const -> DStaticMesh*;
		ENGINE_API auto GetStreamingBounds() const -> FBox override;
		ENGINE_API virtual auto GetLocalBounds() const -> FBox;
		ENGINE_API virtual auto GetBodySetup() const -> DBodySetup*;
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
		auto GetLocalStreamingBounds() const -> FBox;
		ENGINE_API virtual auto CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
			std::vector<FMaterialRenderBinding*> MaterialBindings) -> std::unique_ptr<FPrimitiveSceneProxy>;

	private:
		friend class FStaticMeshRenderStateRecreateContext;

		ENGINE_API auto GetCollisionStateRevision() const -> uint64 override;
		virtual auto HandleStaticMeshChanged() -> void;
		virtual auto HandleStaticMeshRenderDataChanged() -> void;
		virtual auto HandleStaticMeshCollisionSourceChanged(EBodySetupChange Changes) -> void;
		virtual auto HandleStaticMeshCollisionDataChanged(EBodySetupChange Changes) -> void;

		DPROPERTY(Category = "Static Mesh", Edit)
		TObjectPtr<DStaticMesh> StaticMesh;

		friend class DStaticMesh;
	};
}
