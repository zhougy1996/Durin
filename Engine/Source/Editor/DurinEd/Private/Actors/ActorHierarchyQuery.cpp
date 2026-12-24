#include "Actors/ActorHierarchyQuery.h"

#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"

namespace Durin::ActorHierarchy
{
	auto GetParent(const AActor& Actor) -> AActor*
	{
		auto* Parent = Actor.GetAttachParentActor();
		return Parent && Parent->GetOuter() == Actor.GetOuter() ? Parent : nullptr;
	}

	auto HasFolder(const DLevel& Level, FGuid Id) -> bool
	{
		return !Id.IsValid() || std::ranges::contains(Level.GetActorFolders(), Id, &FActorFolder::Id);
	}

	auto GetEffectiveFolder(const DLevel& Level, const AActor& Actor) -> FGuid
	{
		const auto* Top = &Actor;
		size_t Remaining = Level.GetActors().size();
		while (auto* Parent = GetParent(*Top))
		{
			if (Remaining == 0) return {};
			--Remaining;
			Top = Parent;
		}
		const auto Id = Top->GetFolderId();
		return HasFolder(Level, Id) ? Id : FGuid{};
	}

	auto SelectionRoots(std::span<AActor* const> Actors) -> std::vector<AActor*>
	{
		if (Actors.size() <= 1) return {Actors.begin(), Actors.end()};

		// Memoize shared unselected paths. Selected nodes always cover their children,
		// even when the node itself is nested or will be excluded as a drop target.
		enum class EPath { Covered, Independent, Visiting };
		std::unordered_map<AActor*, EPath> Paths;
		for (auto* Actor : Actors) Paths.emplace(Actor, EPath::Covered);

		std::vector<AActor*> Roots;
		std::vector<AActor*> Path;
		for (auto* Actor : Actors)
		{
			Path.clear();
			auto State = EPath::Independent;
			for (auto* Parent = GetParent(*Actor); Parent; Parent = GetParent(*Parent))
			{
				const auto [It, Added] = Paths.try_emplace(Parent, EPath::Visiting);
				if (!Added)
				{
					State = It->second;
					break;
				}
				Path.push_back(Parent);
			}
			for (auto* Entry : Path) Paths.at(Entry) = State;
			if (State == EPath::Independent) Roots.push_back(Actor);
		}
		return Roots;
	}

	auto VisitSubtrees(const DLevel& Level, std::span<AActor* const> Roots,
		const std::function<bool(AActor&)>& Visit) -> void
	{
		std::vector<AActor*> Pending(Roots.rbegin(), Roots.rend());
		std::unordered_set<AActor*> Seen;
		while (!Pending.empty())
		{
			auto* Actor = Pending.back();
			Pending.pop_back();
			if (!Seen.insert(Actor).second || !Level.ContainsActor(Actor)) continue;
			if (!Visit(*Actor)) return;

			// A root may attach to any owned scene component. A foreign non-root
			// component alone does not establish an actor attachment.
			for (const auto& Owned : Actor->GetComponents())
			{
				auto* Component = Cast<DSceneComponent>(Owned.Get());
				if (!Component) continue;
				for (const auto& Link : Component->GetAttachChildren())
				{
					auto* Child = Link ? Link->GetOwner() : nullptr;
					if (Child && Child->GetRootComponent() == Link.Get() && GetParent(*Child) == Actor)
						Pending.push_back(Child);
				}
			}
		}
	}
}
