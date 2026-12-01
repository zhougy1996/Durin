#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "Delegates/Delegate.h"
#include "LevelEditorAPI.h"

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

		LEVELEDITOR_API auto CanSelectActor(const AActor* Actor) const -> bool;
		LEVELEDITOR_API auto SelectActor(AActor* Actor) -> void;
		LEVELEDITOR_API auto ToggleActorSelection(AActor* Actor) -> void;
		LEVELEDITOR_API auto SetSelectedActors(const std::vector<AActor*>& Actors, AActor* PrimaryActor = nullptr) -> void;
		LEVELEDITOR_API auto ClearSelection() -> void;
		LEVELEDITOR_API auto SelectComponent(DActorComponent* Component) -> void;

		// Reports the actor acted on, including a toggled-off actor. Clear reports nullptr.
		TMulticastDelegate<void(AActor*)> OnActorSelectionApplied;

		FLevelEditorSelectionSet(const FLevelEditorSelectionSet&) = delete;
		auto operator=(const FLevelEditorSelectionSet&) -> FLevelEditorSelectionSet& = delete;

	private:
		friend struct FLevelEditorContext;
		FLevelEditorSelectionSet(std::function<DWorld*()> InResolveWorld, std::function<void()> InClearElements)
			: ResolveWorld(std::move(InResolveWorld)), ClearElements(std::move(InClearElements)) {}
		auto Synchronize() -> void;
		std::function<DWorld*()> ResolveWorld;
		std::function<void()> ClearElements;
		std::vector<TObjectPtr<AActor>> SelectedActors;
		TObjectPtr<AActor> PrimarySelectedActor;
		TObjectPtr<DActorComponent> SelectedComponent;
	};
}
