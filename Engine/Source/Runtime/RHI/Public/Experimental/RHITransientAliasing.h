#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FRHIViewableResource;

	// Experimental allocation policy. Sharing still requires an explicit ordered handoff.
	enum class ERHITransientAliasing : uint8 { Disabled, Enabled };

	// Null Before acquires a pooled root. Two endpoints discard the current
	// owner and acquire its alias. Null After ends the last owner's lifetime.
	// Recording retains both resources; this barrier does not itself order different queues.
	struct FRHITransientAliasingBarrier final
	{
		FRHIViewableResource* Before = nullptr;
		FRHIViewableResource* After = nullptr;
	};
}
