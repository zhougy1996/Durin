#pragma once

#include "CoreMinimal.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	// Synthetic child membership for isolated tests without streaming IO.
	struct FWorldLevelTestAccess
	{
#if DURIN_WITH_EDITOR && DO_CHECK
		static size_t BoundsChecks(const DWorldPartition& Grid) { return Grid.LastBoundsChecks; }
		static size_t CellAdvances(const DWorldPartition& Grid) { return Grid.LastCellAdvances; }
		static uint64 TakeMembershipProbes(DLevel& Level) { return std::exchange(Level.MembershipProbes, 0); }
#endif
		static void Attach(DWorld& World, DLevel* Level) { World.AddLevelMembership(Level); }
		static void Detach(DWorld& World, DLevel* Level)
		{
			World.RemoveLevelMembership(Level);
			Level->SetOwningWorld(nullptr);
		}
		static AActor* SpawnDeferred(DWorld& World, DClass* Type, const FActorSpawnParameters& Params)
		{
			return World.SpawnActorInternal(Type, Params, false);
		}
	};
}
