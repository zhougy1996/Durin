#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	// Configures time, garbage-pressure, and object-growth triggers for automatic collection.
	struct FGarbageCollectionSettings
	{
		bool bEnabled = true;
		double IntervalSeconds = 60.0;
		double MaxIntervalSeconds = 600.0;
		double IntervalBackoffMultiplier = 2.0;
		uint64 PendingKillThreshold = 128;
		uint64 ObjectGrowthThreshold = 1024;
		bool bAllowIncrementalReachability = false;
		double IncrementalReachabilityTimeLimit = 0.005;
		bool bAllowIncrementalGather = false;
		double IncrementalGatherTimeLimit = 0.0;
		bool bIncrementalBeginDestroyEnabled = true;
		bool bAllowParallelGC = true;
	};

	ENGINE_API auto ConfigureAutomaticGarbageCollection(const FGarbageCollectionSettings& Settings, double CurrentTime) -> void;
}
