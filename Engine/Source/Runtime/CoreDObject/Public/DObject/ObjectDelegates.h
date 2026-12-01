#pragma once

#include "CoreDObjectAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DObject;
	struct FPropertyChangedEvent;

	COREDOBJECT_API auto OnObjectPropertyChanged() -> TMulticastDelegate<void(DObject&, const FPropertyChangedEvent&)>&;
}
