#pragma once

#include "CoreMinimal.h"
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
		auto ResolveDefaultComponent(AActor* Actor) -> DActorComponent*;
		auto ResolveSelectedComponent(AActor* Actor, DActorComponent* SelectedComponent) -> DActorComponent*;
		auto ResolveSelectedSceneComponent(const FLevelEditorSelectionSet* Selection) -> DSceneComponent*;
		auto CanEditComponent(const DSceneComponent* Component, bool bReadOnly) -> bool;
	} // namespace DetailsPanelTargeting
} // namespace Durin::LevelEditor
