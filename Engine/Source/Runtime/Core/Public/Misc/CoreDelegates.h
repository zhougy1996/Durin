#pragma once

#include "CoreMinimal.h"
#include "CoreAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	// Process lifecycle notifications. Bind, remove and dispatch on the game thread.
	struct FCoreDelegates
	{
		// Stop producing new work before host and service teardown starts.
		static CORE_API TMulticastDelegate<void()> OnPreExit;

		// All OnPreExit listeners have returned. Drain work that needs live services.
		static CORE_API TMulticastDelegate<void()> OnExit;
	};
}
