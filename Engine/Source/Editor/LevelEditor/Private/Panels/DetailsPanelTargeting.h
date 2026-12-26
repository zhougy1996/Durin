#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectPtr.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DSceneComponent;
}

namespace Durin::LevelEditor
{
	class FLevelEditorSelectionSet;

	namespace DetailsPanelTargeting
	{
		// A changed stamp requires comparing the captured dependencies, not a forced rebuild.
		struct FComponentRevision
		{
			uint64 Membership = 0;
			uint64 Objects = 0;
			uint64 Names = 0;
			auto operator==(const FComponentRevision&) const -> bool = default;
		};
		auto GetComponentRevision(const AActor& Actor) -> FComponentRevision;

		struct FVolumeSelection
		{
			bool Enabled;
			bool Unbound;
			bool MixedEnabled = false;
			bool MixedUnbound = false;
		};
		auto GetVolumeSelection(std::span<const TObjectPtr<AActor>> Actors) -> std::optional<FVolumeSelection>;
		auto SetVolumeFlag(std::span<const TObjectPtr<AActor>> Actors, FName Name, bool Value) -> void;
		auto IsLiveComponent(const DActorComponent* Component) -> bool;
		auto ResolveSelectedComponent(AActor* Actor, DActorComponent* SelectedComponent) -> DActorComponent*;

		// Both views inspect the same primary target. Single-object views must opt out of multi-selection.
		struct FTarget
		{
			TObjectKey<AActor> Actor;
			TObjectKey<DActorComponent> Component;
			std::vector<TObjectKey<AActor>> Actors;
			bool bMultiple = false;
			bool bGenerated = false;
			bool bReadOnly = false;
			auto InspectedObject() const -> DObject*;
			auto SceneComponent() const -> DSceneComponent*;
			friend auto operator==(const FTarget&, const FTarget&) -> bool = default;
		};
		auto ResolveTarget(const FLevelEditorSelectionSet* Selection, bool bReadOnly, const FTarget* Locked = nullptr) -> FTarget;
	} // namespace DetailsPanelTargeting
} // namespace Durin::LevelEditor
