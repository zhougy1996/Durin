#pragma once
#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/ObjectMacros.h"
#include "DObject/DObjectFwd.h"

namespace Durin { struct FDObjectItem; }

namespace Durin::Private
{
	// The callback can inspect Reachable and restore editing flags before purge callbacks run.
	COREDOBJECT_API auto CollectGarbageWithPostReachability(EObjectFlags KeepFlags, bool bPerformFullPurge,
		const std::function<void()>& PostReachability) -> void;

	// The mark has closed but some unreachable objects still await retirement.
	auto IsObjectRetirementPending() -> bool;

	auto MarkNewObject(uint32 Index, FDObjectItem& Item) -> void;

	// Only flags retained by the current snapshot can create late roots.
	auto MarkNewKeepFlags(DObject* Object, EObjectFlags Added) -> void;

	// Request intent only; Engine chooses retention policy at its safe point.
	COREDOBJECT_API auto IsFullPurgeRequested() -> bool;
}
