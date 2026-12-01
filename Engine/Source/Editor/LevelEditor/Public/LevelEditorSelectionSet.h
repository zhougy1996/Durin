#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DWorld;
}

namespace Durin::LevelEditor
{
	class FLevelEditorSelectionSet
	{
	public:
		auto GetSelectedActors() const -> const std::vector<TObjectPtr<AActor>>& { return SelectedActors; }
		auto GetPrimarySelectedActor() const -> AActor* { return PrimarySelectedActor.Get(); }
		auto GetSelectedComponent() const -> DActorComponent* { return SelectedComponent.Get(); }
		auto IsActorSelected(const AActor* Actor) const -> bool
		{
			return Actor && std::ranges::contains(SelectedActors, Actor, [](const auto& Entry) { return Entry.Get(); });
		}

	private:
		friend struct FLevelEditorContext;
		auto Synchronize(DWorld* World) -> void;
		auto SetSelectedActors(DWorld* World, const std::vector<AActor*>& Actors, AActor* Primary) -> void;
		auto SelectActor(DWorld* World, AActor* Actor) -> void;
		auto ToggleActorSelection(AActor* Actor) -> void;
		auto SelectComponent(DActorComponent* Component) -> void;
		auto Clear() -> void;

		std::vector<TObjectPtr<AActor>> SelectedActors;
		TObjectPtr<AActor> PrimarySelectedActor;
		TObjectPtr<DActorComponent> SelectedComponent;
	};
}
