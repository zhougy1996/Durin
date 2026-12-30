#include "Materials/ObjectCacheContext.h"
#include "ComponentBindings.h"
#include "Texture/Texture.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "StaticMesh/StaticMesh.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialInstance.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		void VisitMeshBindings(EObjectQueryScope Scope, auto&& Visit)
		{
			for (auto* Component : GDObjectArray.GetObjectsOfClass<DStaticMeshComponent>(Scope))
				if (auto* Mesh = Component->GetStaticMesh()) Visit(Component, Mesh);
		}

		void VisitMaterialBindings(EObjectQueryScope Scope, auto&& Visit)
		{
			std::vector<DMaterialInterface*> Materials;
			for (auto* Component : GDObjectArray.GetObjectsOfClass<DPrimitiveComponent>(Scope))
			{
				if (Scope == EObjectQueryScope::LiveOnly)
				{
					if (!IsValid(Component) || !Component->IsRegistered()) continue;
					if (!Component->HasSceneProxy() && !Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled()) continue;
				}
				else if (!Component->HasSceneProxy()) continue;
				Materials.clear();
				Component->GetUsedMaterials(Materials);
				Visit(Component, Materials);
			}
		}
	}

	auto Private::GetPrimitivesWithChangedBindings(std::span<DObject* const> Owners) -> std::unordered_set<DPrimitiveComponent*>
	{
		// Ordinary queries exclude retired objects. A published binding still needs
		// removal even when its component or asset has already been marked.
		std::unordered_set<DPrimitiveComponent*> Result;
		std::unordered_set<DStaticMesh*> Meshes;
		// Only reconstruction replaces a material proxy. Eliminating a texture
		// or parent on a live material updates its installed proxy in place.
		const bool Reconstructing = GDObjectArray.IsReconstructingObjects();
		for (auto* Owner : Owners)
		{
			if (auto* Primitive = Cast<DPrimitiveComponent>(Owner))
			{
				if (Primitive->HasSceneProxy()) Result.insert(Primitive);
			}
			else if (auto* Mesh = Cast<DStaticMesh>(Owner)) Meshes.insert(Mesh);
			else if (auto* Material = Cast<DMaterialInterface>(Owner); Reconstructing && Material)
			{
				VisitMaterialBindings(EObjectQueryScope::IncludeUnpublished, [&](auto* Component, const auto& Used) {
					if (std::ranges::contains(Used, Material)) Result.insert(Component);
				});
			}
		}
		if (!Meshes.empty())
			VisitMeshBindings(EObjectQueryScope::IncludeUnpublished, [&](auto* Component, auto* Mesh) {
				if (Component->HasSceneProxy() && Meshes.contains(Mesh)) Result.insert(Component);
			});
		return Result;
	}

	struct FObjectCacheContext::FState
	{
		std::optional<std::unordered_map<const DStaticMesh*, std::vector<DStaticMeshComponent*>>> ComponentsByMesh;
		std::optional<std::unordered_map<const DStaticMesh*, std::vector<DStaticMesh*>>> CollisionDependents;
		std::optional<std::unordered_map<const DMaterialInterface*, std::vector<DPrimitiveComponent*>>> PrimitivesByMaterial;
		std::optional<std::unordered_map<const DTexture*, std::vector<DMaterialInterface*>>> TextureUsers;
	};

	FObjectCacheContext::FObjectCacheContext() = default;
	FObjectCacheContext::~FObjectCacheContext() = default;

	auto FObjectCacheContext::GetState() -> FState&
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!State) State = std::make_unique<FState>();
		return *State;
	}

	auto FObjectCacheContext::GetStaticMeshComponents(const DStaticMesh* Mesh)
		-> std::vector<DStaticMeshComponent*>
	{
		if (!IsValid(Mesh)) return {};
		auto& Snapshot = GetState();
		if (!Snapshot.ComponentsByMesh)
		{
			auto& Index = Snapshot.ComponentsByMesh.emplace();
			VisitMeshBindings(EObjectQueryScope::LiveOnly, [&](auto* Component, auto* Mesh) {
				Index[Mesh].push_back(Component);
			});
		}
		const auto It = Snapshot.ComponentsByMesh->find(Mesh);
		if (It == Snapshot.ComponentsByMesh->end()) return {};
		return It->second;
	}

	auto FObjectCacheContext::GetStaticMeshesUsingComplexCollision(const DStaticMesh* Source)
		-> std::vector<DStaticMesh*>
	{
		auto& Snapshot = GetState();
		if (!Snapshot.CollisionDependents)
		{
			auto& Index = Snapshot.CollisionDependents.emplace();
			for (auto* Mesh : GDObjectArray.GetObjectsOfClass<DStaticMesh>(EObjectQueryScope::LiveOnly))
			{
				if (auto* Proxy = Mesh->GetComplexCollisionMesh(); Proxy && Proxy != Mesh)
					Index[Proxy].push_back(Mesh);
			}
		}
		const auto It = Snapshot.CollisionDependents->find(Source);
		if (It == Snapshot.CollisionDependents->end()) return {};
		return It->second;
	}

	auto FObjectCacheContext::GetPrimitivesAffectedByMaterial(const DMaterialInterface* Material)
		-> std::vector<DPrimitiveComponent*>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		std::unordered_set<DMaterialInterface*> Materials;
		for (auto* Affected : GetMaterialsAffectedByMaterial(Material)) Materials.insert(Affected);
		return GetPrimitivesUsingMaterials(Materials);
	}

	auto FObjectCacheContext::GetPrimitivesUsingShaderOwners(const std::unordered_set<DMaterialInterface*>& Owners)
		-> std::vector<DPrimitiveComponent*>
	{
		std::vector<DPrimitiveComponent*> Result;
		VisitMaterialBindings(EObjectQueryScope::LiveOnly, [&](auto* Component, const auto& Materials) {
			if (std::ranges::any_of(Materials, [&](auto* Used) {
				return IsValid(Used) && Owners.contains(Used->ResolveShaderResourceOwner());
			})) Result.push_back(Component);
		});
		return Result;
	}

	auto FObjectCacheContext::GetPrimitivesUsingMaterials(const std::unordered_set<DMaterialInterface*>& Materials)
		-> std::vector<DPrimitiveComponent*>
	{
		if (Materials.empty()) return {};
		auto& Snapshot = GetState();
		if (!Snapshot.PrimitivesByMaterial)
		{
			auto& Index = Snapshot.PrimitivesByMaterial.emplace();
			VisitMaterialBindings(EObjectQueryScope::LiveOnly, [&](auto* Component, const auto& Materials) {
				for (auto* Used : Materials)
					if (Used) Index[Used].push_back(Component);
			});
		}
		std::unordered_set<DPrimitiveComponent*> Result;
		for (auto* Affected : Materials)
		{
			const auto It = Snapshot.PrimitivesByMaterial->find(Affected);
			if (It != Snapshot.PrimitivesByMaterial->end())
				Result.insert(It->second.begin(), It->second.end());
		}
		return {Result.begin(), Result.end()};
	}

	auto FObjectCacheContext::GetMaterialsAffectedByTexture(const DTexture* Texture)
		-> std::vector<DMaterialInterface*>
	{
		if (!IsValid(Texture) || (Texture->GetPackage() && Texture->GetPackage()->IsGraphPrivate()))
			return {};
		auto& TextureUsers = GetState().TextureUsers;
		if (!TextureUsers)
		{
			auto& Users = TextureUsers.emplace();
			std::vector<DTexture*> Used;
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Material) || Material->IsTemplateObject()) continue;
				if (const auto* Package = Material->GetPackage(); Package && Package->IsGraphPrivate()) continue;
				Material->GetUsedTextures(Used);
				for (auto* Asset : Used) Users[Asset].push_back(Material);
			}
		}
		return (*TextureUsers)[Texture];
	}

	auto FObjectCacheContext::GetMaterialsAffectedByMaterial(const DMaterialInterface* Material)
		-> std::vector<DMaterialInterface*>
	{
		auto* Root = const_cast<DMaterialInterface*>(Material);
		return GetMaterialsAffectedByMaterials({&Root, 1});
	}

	auto FObjectCacheContext::GetMaterialsAffectedByMaterials(std::span<DMaterialInterface* const> Materials)
		-> std::vector<DMaterialInterface*>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		std::unordered_set<const DMaterialInterface*> Roots(Materials.begin(), Materials.end());
		Roots.erase(nullptr);
		std::vector<DMaterialInterface*> Result;
		if (Roots.empty()) return Result;
		std::unordered_set<const DMaterialInterface*> Visited;
		for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
		{
			if (!IsValid(Material)) continue;
			Visited.clear();
			for (auto* Node = Material; Node && Visited.insert(Node).second; Node = Node->GetParent())
				if (Roots.contains(Node))
				{
					Result.push_back(Material);
					break;
				}
		}
		return Result;
	}
}
