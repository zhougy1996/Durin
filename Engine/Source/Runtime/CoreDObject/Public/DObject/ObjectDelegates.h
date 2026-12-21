#pragma once

#include "CoreDObjectAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DObject;
	struct FPropertyChangedEvent;

	// Borrowed batch before the first BeginDestroy in a sweep or compatible overwrite.
	// Release external bindings only. Reachability and destruction order are fixed.
	COREDOBJECT_API auto OnObjectsPendingDestruction() -> TMulticastDelegate<void(std::span<DObject* const>)>&;

	// Once after marking, before sweep. Only owners whose eliminable edges were cleared.
	COREDOBJECT_API auto OnObjectReferencesEliminated() -> TMulticastDelegate<void(std::span<DObject* const>)>&;

	COREDOBJECT_API auto OnObjectPropertyChanged() -> TMulticastDelegate<void(DObject&, const FPropertyChangedEvent&)>&;
}
