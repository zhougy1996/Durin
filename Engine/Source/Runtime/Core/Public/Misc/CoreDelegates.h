#pragma once

#include "CoreMinimal.h"
#include "CoreAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	// Process lifecycle notifications. Bind, remove and dispatch on the game thread.
	struct FCoreDelegates
	{
		// Close admission and drain owner-specific work while host and asset
		// services still exist. Listeners must be independent of callback order.
		static CORE_API TMulticastDelegate<void()> OnPreExit;

		// Host and asset services have retired. CoreDObject terminates here, so
		// listeners must not depend on live objects or on delegate ordering.
		static CORE_API TMulticastDelegate<void()> OnExit;
	};
}
