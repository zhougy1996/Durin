#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
}

namespace Durin::LevelEditor
{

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
	} // namespace DetailsPanelTargeting
} // namespace Durin::LevelEditor
