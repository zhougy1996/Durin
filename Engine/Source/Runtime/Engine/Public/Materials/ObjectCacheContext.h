#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	class DMaterialInterface;
	class DPrimitiveComponent;
	class DTexture;
	class DStaticMesh;
	class DStaticMeshComponent;

	// Game-thread queries. Consume borrowed objects before mutation or GC.
	class FObjectCacheContext
	{
	public:
		ENGINE_API FObjectCacheContext();
		ENGINE_API ~FObjectCacheContext();
		FObjectCacheContext(const FObjectCacheContext&) = delete;
		auto operator=(const FObjectCacheContext&) -> FObjectCacheContext& = delete;
		// Includes unregistered components. Render consumers filter registration separately.
		ENGINE_API auto GetMaterialsAffectedByTexture(const DTexture* Texture) -> std::vector<DMaterialInterface*>;
		ENGINE_API auto GetStaticMeshComponents(const DStaticMesh* Mesh)
			-> std::vector<DStaticMeshComponent*>;
		// Registered primitives with a proxy or a PSO request using the material or a descendant.
		ENGINE_API auto GetPrimitivesAffectedByMaterial(const DMaterialInterface* Material)
			-> std::vector<DPrimitiveComponent*>;
		ENGINE_API auto GetMaterialsAffectedByMaterials(std::span<DMaterialInterface* const> Materials)
			-> std::vector<DMaterialInterface*>;
		ENGINE_API auto GetMaterialsAffectedByMaterial(const DMaterialInterface* Material)
			-> std::vector<DMaterialInterface*>;
		// Exact interface bindings for structural edits, resolved permutations for shader delivery.
		static auto GetPrimitivesUsingShaderOwners(const std::unordered_set<DMaterialInterface*>& Owners)
			-> std::vector<DPrimitiveComponent*>;
		auto GetPrimitivesUsingMaterials(const std::unordered_set<DMaterialInterface*>& Materials)
			-> std::vector<DPrimitiveComponent*>;
	private:
		friend class DStaticMesh;
		auto GetStaticMeshesUsingComplexCollision(const DStaticMesh* Source) -> std::vector<DStaticMesh*>;
		struct FState;
		auto GetState() -> FState&;
		std::unique_ptr<FState> State;
	};
}
