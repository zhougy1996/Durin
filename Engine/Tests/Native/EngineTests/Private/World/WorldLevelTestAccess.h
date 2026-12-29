#pragma once

#include "CoreMinimal.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	// Synthetic child membership for isolated tests without streaming IO.
	struct FWorldLevelTestAccess
	{
		static size_t VolumeCount(const DWorld& World) { return World.PostProcessVolumes.size(); }
		static void Attach(DWorld& World, DLevel* Level) { World.AddLevelMembership(Level); Level->bIsVisible = true; }
		static void Detach(DWorld& World, DLevel* Level)
		{
			World.RemoveLevelMembership(Level);
			Level->SetOwningWorld(nullptr);
		}
	};
}
