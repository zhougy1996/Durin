#include "LevelEditorSelectionSet.h"

#include "Engine/Actor.h"
#include "Engine/World.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorSelectionSet::CanSelectActor(const AActor* Actor) const -> bool
	{
		const auto* World = ResolveWorld();
		return Actor && World && World->ContainsActor(Actor);
	}

	auto FLevelEditorSelectionSet::Synchronize() -> void
	{
		auto* World = ResolveWorld();
		std::erase_if(SelectedActors, [World](const TObjectPtr<AActor>& Actor) { return !Actor || World == nullptr || !World->ContainsActor(Actor.Get()); });
		if (!SelectedActors.empty() && !IsActorSelected(PrimarySelectedActor.Get()))
		{
			PrimarySelectedActor = SelectedActors.back();
		}
		else if (SelectedActors.empty()) PrimarySelectedActor = nullptr;
		AActor* Primary = PrimarySelectedActor.Get();
		if (!Primary || !SelectedComponent || !Primary->OwnsComponent(SelectedComponent.Get()))
		{
			SelectedComponent = nullptr;
		}
	}

	auto FLevelEditorSelectionSet::SelectActor(AActor* Actor) -> void
	{
		ClearElements();
		SelectedActors.clear();
		SelectedComponent = nullptr;
		PrimarySelectedActor = nullptr;
		if (CanSelectActor(Actor))
		{
			SelectedActors.emplace_back(Actor);
			PrimarySelectedActor = Actor;
		}
		OnActorSelectionApplied.Broadcast(GetPrimarySelectedActor());
	}

	auto FLevelEditorSelectionSet::ToggleActorSelection(AActor* Actor) -> void
	{
		if (!CanSelectActor(Actor)) return;
		if (GetSelectedComponent()) ClearElements();
		const auto It = std::ranges::find_if(SelectedActors, [Actor](const TObjectPtr<AActor>& Entry) { return Entry.Get() == Actor; });
		if (It == SelectedActors.end())
		{
			SelectedActors.emplace_back(Actor);
			PrimarySelectedActor = Actor;
		}
		else
		{
			SelectedActors.erase(It);
			if (PrimarySelectedActor.Get() == Actor) PrimarySelectedActor = SelectedActors.empty() ? nullptr : SelectedActors.back();
		}
		SelectedComponent = nullptr;
		OnActorSelectionApplied.Broadcast(Actor);
	}

	auto FLevelEditorSelectionSet::SetSelectedActors(const std::vector<AActor*>& Actors, AActor* PrimaryActor) -> void
	{
		if (GetSelectedComponent()) ClearElements();
		auto* World = ResolveWorld();
		SelectedActors.clear();
		std::unordered_set<AActor*> Seen;
		Seen.reserve(Actors.size());
		for (AActor* Actor : Actors)
		{
			if (World && World->ContainsActor(Actor) && Seen.insert(Actor).second) SelectedActors.emplace_back(Actor);
		}
		PrimarySelectedActor = Seen.contains(PrimaryActor) ? PrimaryActor : (SelectedActors.empty() ? nullptr : SelectedActors.back().Get());
		SelectedComponent = nullptr;
		OnActorSelectionApplied.Broadcast(GetPrimarySelectedActor());
	}

	auto FLevelEditorSelectionSet::ClearSelection() -> void
	{
		SelectedActors.clear();
		PrimarySelectedActor = nullptr;
		SelectedComponent = nullptr;
		ClearElements();
		OnActorSelectionApplied.Broadcast(nullptr);
	}

	auto FLevelEditorSelectionSet::SelectComponent(DActorComponent* Component) -> void
	{
		AActor* Primary = PrimarySelectedActor.Get();
		auto* Next = Primary && Component && Primary->OwnsComponent(Component) ? Component : nullptr;
		if (GetSelectedComponent() == Next) return;
		SelectedComponent = Next;
		ClearElements();
	}
}
