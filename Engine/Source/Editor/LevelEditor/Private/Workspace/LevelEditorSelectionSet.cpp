#include "LevelEditorSelectionSet.h"

#include "Engine/Actor.h"
#include "Engine/World.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorSelectionSet::Synchronize(DWorld* World) -> void
	{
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

	auto FLevelEditorSelectionSet::SelectActor(DWorld* World, AActor* Actor) -> void
	{
		Clear();
		if (World && World->ContainsActor(Actor))
		{
			SelectedActors.emplace_back(Actor);
			PrimarySelectedActor = Actor;
		}
	}

	auto FLevelEditorSelectionSet::ToggleActorSelection(AActor* Actor) -> void
	{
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
	}

	auto FLevelEditorSelectionSet::SetSelectedActors(DWorld* World, const std::vector<AActor*>& Actors, AActor* PrimaryActor) -> void
	{
		SelectedActors.clear();
		for (AActor* Actor : Actors)
		{
			if (World && World->ContainsActor(Actor) && !IsActorSelected(Actor)) SelectedActors.emplace_back(Actor);
		}
		PrimarySelectedActor = IsActorSelected(PrimaryActor) ? PrimaryActor : (SelectedActors.empty() ? nullptr : SelectedActors.back().Get());
		SelectedComponent = nullptr;
	}

	auto FLevelEditorSelectionSet::Clear() -> void
	{
		SelectedActors.clear();
		PrimarySelectedActor = nullptr;
		SelectedComponent = nullptr;
	}

	auto FLevelEditorSelectionSet::SelectComponent(DActorComponent* Component) -> void
	{
		AActor* Primary = PrimarySelectedActor.Get();
		SelectedComponent = Primary && Component && Primary->OwnsComponent(Component) ? Component : nullptr;
	}
}
