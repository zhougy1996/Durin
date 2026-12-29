#pragma once

#include "CoreMinimal.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	struct FWorldLevelTestAccess
	{
		// Charge the remaining allowance from a registration callback without stalling the thread.
		static void ExhaustAdditionBudget(DWorld& World) { World.AddToWorldTime = World.LevelStreamingActorsUpdateTimeLimit; }
		static void ExhaustRemovalBudget(DWorld& World) { World.RemoveFromWorldTime = World.LevelStreamingUnregisterComponentsTimeLimit; }
		static size_t VolumeCount(const DWorld& World) { return World.PostProcessVolumes.size(); }
		static void Attach(DWorld& World, DLevel* Level) { World.AddLevelMembership(Level); Level->bIsVisible = true; }
		static void Detach(DWorld& World, DLevel* Level)
		{
			World.RemoveLevelMembership(Level);
			Level->SetOwningWorld(nullptr);
		}
	};
}
