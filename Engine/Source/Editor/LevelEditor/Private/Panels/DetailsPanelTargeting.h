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
