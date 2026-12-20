#pragma once

#include "CoreDObjectAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DObject;
	struct FPropertyChangedEvent;

	// Once after marking, before sweep. Only owners whose eliminable edges were cleared.
	COREDOBJECT_API auto OnObjectReferencesEliminated() -> TMulticastDelegate<void(std::span<DObject* const>)>&;

	COREDOBJECT_API auto OnObjectPropertyChanged() -> TMulticastDelegate<void(DObject&, const FPropertyChangedEvent&)>&;
}
