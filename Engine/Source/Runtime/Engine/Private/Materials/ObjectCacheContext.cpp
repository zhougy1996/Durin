#include "Materials/ObjectCacheContext.h"
#include "ComponentBindings.h"
#include "Texture/Texture.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "StaticMesh/StaticMesh.h"
#include "DObject/ObjectGraphReplacement.h"
#include "MaterialDependencyIndex.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialInstance.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace Private
	{
		auto GetMaterialDependencyIndex() -> FMaterialDependencyIndex&
		{
			static FMaterialDependencyIndex Index;
			return Index;
		}
		static auto SetEdge(FMaterialDependencyIndex& Index, FObjectKey Child, FObjectKey Parent) -> void
		{
			const auto Existing = Index.Parents.find(Child);
			if (Existing != Index.Parents.end())
			{
				if (Existing->second == Parent) return;
				const auto Children = Index.Children.find(Existing->second);
				if (Children != Index.Children.end())
				{
					Children->second.erase(Child);
					if (Children->second.empty()) Index.Children.erase(Children);
				}
				Index.Parents.erase(Existing);
			}
			else if (Parent.IsNull()) return;
			if (!Parent.IsNull())
			{
				Index.Parents.emplace(Child, Parent);
				Index.Children[Parent].insert(Child);
			}
			if (++Index.Revision == 0) ++Index.Revision;
		}
		auto RefreshMaterialDependency(DMaterialInterface& Material) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			const FObjectKey Key(&Material);
			if (!Key.IsNull()) SetEdge(GetMaterialDependencyIndex(), Key, FObjectKey(Material.GetParent()));
		}
		auto RemoveMaterialDependency(DMaterialInterface& Material) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			SetEdge(GetMaterialDependencyIndex(), FObjectKey(&Material), {});
		}
		auto PrepareMaterialDependencyReplacement(const FObjectReplacementMap& Map) -> FMaterialDependencyIndex
		{
			FMaterialDependencyIndex Candidate;
			Candidate.Revision = GetMaterialDependencyIndex().Revision + 1;
			if (Candidate.Revision == 0) ++Candidate.Revision;
			for (const auto& [Child, Parent] : GetMaterialDependencyIndex().Parents)
			{
				auto* Object = Child.ResolveObjectPtr();
				if (!Object || Map.Find(Object)) continue;
				auto ParentKey = Parent;
				if (const auto* Entry = Map.Find(Parent.ResolveObjectPtr())) ParentKey = FObjectKey(Entry->Replacement);
				SetEdge(Candidate, Child, ParentKey);
			}
			for (auto* Object : Map.GetPreparedObjects())
				if (auto* Material = Cast<DMaterialInterface>(Object))
				{
					auto* Parent = Material->GetParent();
					if (const auto* Entry = Map.Find(Parent)) Parent = Cast<DMaterialInterface>(Entry->Replacement);
					SetEdge(Candidate, FObjectKey(Material), FObjectKey(Parent));
				}
			return Candidate;
		}
	}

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

		struct FComponentSnapshot
		{
			std::optional<std::unordered_map<const DStaticMesh*, std::vector<DStaticMeshComponent*>>> ComponentsByMesh;
			std::optional<std::unordered_map<const DStaticMesh*, std::vector<DStaticMesh*>>> CollisionDependents;
			std::optional<std::unordered_map<const DMaterialInterface*, std::vector<DPrimitiveComponent*>>> PrimitivesByMaterial;
		};
	}

	auto Private::GetPrimitivesWithChangedBindings(std::span<DObject* const> Owners) -> std::unordered_set<DPrimitiveComponent*>
	{
		// Ordinary cache iterators skip garbage. A published binding still needs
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
		std::unique_ptr<FComponentSnapshot> Components;
		bool bDiscoveryOpen = true;
		std::optional<std::unordered_map<const DTexture*, std::vector<DMaterialInterface*>>> TextureUsers;
		std::unordered_set<FObjectKey> Admitted;
		std::unordered_map<FObjectKey, std::vector<FObjectKey>> Children;

		auto CheckDiscovery() const -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			requiref(bDiscoveryOpen, "Object cache discovery cannot resume after external notifications.");
		}

		auto GetComponents() -> FComponentSnapshot&
		{
			if (!Components) Components = std::make_unique<FComponentSnapshot>();
			return *Components;
		}
		auto Capture(FObjectKey Key) -> const std::vector<FObjectKey>&
		{
			const auto [It, Inserted] = Children.try_emplace(Key);
			if (!Inserted) return It->second;
			const auto& Index = Private::GetMaterialDependencyIndex();
			if (const auto Found = Index.Children.find(Key); Found != Index.Children.end())
				It->second.assign(Found->second.begin(), Found->second.end());
			auto* Material = Cast<DMaterialInterface>(Key.ResolveObjectPtr());
			if (Material)
			{
				const auto* Package = Material->GetPackage();
				if (IsValid(Material) && !Material->IsTemplateObject() && (!Package || !Package->IsGraphPrivate()))
					Admitted.emplace(Key);
			}
			return It->second;
		}

		static auto SortedMaterials(std::vector<DMaterialInterface*> Objects) -> TObjectCacheIterator<DMaterialInterface>
		{
			std::ranges::sort(Objects, {}, [](auto* Object) { return FObjectKey(Object); });
			return TObjectCacheIterator<DMaterialInterface>(std::move(Objects));
		}
	};

	FObjectCacheContext::FObjectCacheContext() : State(std::make_unique<FState>())
	{ if (GIsGameThreadIdInitialized) CheckGameThread(); }
	FObjectCacheContext::~FObjectCacheContext() = default;
	auto FObjectCacheContext::EndDiscovery() -> void { if (GIsGameThreadIdInitialized) CheckGameThread(); State->bDiscoveryOpen = false; }

	auto FObjectCacheContext::GetStaticMeshComponents(const DStaticMesh* Mesh)
		-> TObjectCacheIterator<DStaticMeshComponent>
	{
		State->CheckDiscovery();
		if (!IsValid(Mesh)) return TObjectCacheIterator<DStaticMeshComponent>({});
		auto& Snapshot = State->GetComponents();
		if (!Snapshot.ComponentsByMesh)
		{
			auto& Index = Snapshot.ComponentsByMesh.emplace();
			VisitMeshBindings(EObjectQueryScope::LiveOnly, [&](auto* Component, auto* Mesh) {
				Index[Mesh].push_back(Component);
			});
		}
		const auto It = Snapshot.ComponentsByMesh->find(Mesh);
		if (It == Snapshot.ComponentsByMesh->end()) return TObjectCacheIterator<DStaticMeshComponent>({});
		return TObjectCacheIterator<DStaticMeshComponent>(It->second);
	}

	auto FObjectCacheContext::GetStaticMeshesUsingComplexCollision(const DStaticMesh* Source)
		-> TObjectCacheIterator<DStaticMesh>
	{
		State->CheckDiscovery();
		auto& Snapshot = State->GetComponents();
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
		if (It == Snapshot.CollisionDependents->end()) return TObjectCacheIterator<DStaticMesh>({});
		return TObjectCacheIterator<DStaticMesh>(It->second);
	}

	auto FObjectCacheContext::GetPrimitivesAffectedByMaterial(const DMaterialInterface* Material)
		-> TObjectCacheIterator<DPrimitiveComponent>
	{
		State->CheckDiscovery();
		std::unordered_set<DMaterialInterface*> Materials;
		for (auto* Affected : GetMaterialsAffectedByMaterial(Material)) Materials.insert(Affected);
		return GetPrimitivesUsingMaterials(Materials);
	}

	auto FObjectCacheContext::GetPrimitivesUsingMaterials(const std::unordered_set<DMaterialInterface*>& Materials)
		-> TObjectCacheIterator<DPrimitiveComponent>
	{
		State->CheckDiscovery();
		if (Materials.empty()) return TObjectCacheIterator<DPrimitiveComponent>({});
		auto& Snapshot = State->GetComponents();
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
		return TObjectCacheIterator<DPrimitiveComponent>({Result.begin(), Result.end()});
	}

	auto FObjectCacheContext::GetMaterialsAffectedByTexture(const DTexture* Texture)
		-> TObjectCacheIterator<DMaterialInterface>
	{
		State->CheckDiscovery();
		if (!IsValid(Texture) || (Texture->GetPackage() && Texture->GetPackage()->IsGraphPrivate()))
			return TObjectCacheIterator<DMaterialInterface>({});
		if (!State->TextureUsers)
		{
			auto& Users = State->TextureUsers.emplace();
			std::vector<DTexture*> Used;
			for (auto* Material : GDObjectArray.GetObjectsOfClass<DMaterialInterface>(EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Material) || Material->IsTemplateObject()) continue;
				if (const auto* Package = Material->GetPackage(); Package && Package->IsGraphPrivate()) continue;
				Material->GetUsedTextures(Used);
				for (auto* Asset : Used) Users[Asset].push_back(Material);
			}
		}
		return FState::SortedMaterials((*State->TextureUsers)[Texture]);
	}

	auto FObjectCacheContext::GetDirectMaterialChildren(const DMaterialInterface* Parent)
		-> TObjectCacheIterator<DMaterialInterface>
	{
		State->CheckDiscovery();
		if (!IsValid(Parent)) return TObjectCacheIterator<DMaterialInterface>({});
		std::vector<DMaterialInterface*> Result;
		for (const auto Key : State->Capture(FObjectKey(Parent)))
		{
			State->Capture(Key);
			if (State->Admitted.contains(Key))
				if (auto* Child = Cast<DMaterialInstance>(Key.ResolveObjectPtr()); IsValid(Child)) Result.push_back(Child);
		}

		return FState::SortedMaterials(std::move(Result));
	}

	auto FObjectCacheContext::GetMaterialsAffectedByMaterial(const DMaterialInterface* Material)
		-> TObjectCacheIterator<DMaterialInterface>
	{
		auto* Root = const_cast<DMaterialInterface*>(Material);
		return GetMaterialsAffectedByMaterials({&Root, 1});
	}

	auto FObjectCacheContext::GetMaterialsAffectedByMaterials(std::span<DMaterialInterface* const> Materials)
		-> TObjectCacheIterator<DMaterialInterface>
	{
		State->CheckDiscovery();
		std::vector<FObjectKey> Pending;
		for (auto* Material : Materials) if (Material) Pending.emplace_back(Material);
		if (Pending.empty()) return TObjectCacheIterator<DMaterialInterface>({});
		std::unordered_set<FObjectKey> Visited;
		std::vector<DMaterialInterface*> Result;
		while (!Pending.empty())
		{
			const auto Key = Pending.back();
			Pending.pop_back();
			if (!Visited.insert(Key).second) continue;
			const auto& Children = State->Capture(Key);
			if (State->Admitted.contains(Key))
				if (auto* Material = Cast<DMaterialInterface>(Key.ResolveObjectPtr()); IsValid(Material)) Result.push_back(Material);
			Pending.insert(Pending.end(), Children.begin(), Children.end());
		}
		return FState::SortedMaterials(std::move(Result));
	}
}
