#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FRHIResource;

	// Experimental allocation policy. Sharing still requires an explicit ordered handoff.
	enum class ERHITransientAliasing : uint8 { Disabled, Enabled };

	namespace RHIValidation
	{
		// Ordinary pooled resources have ordered lifetimes but no native alias barrier.
		enum class EPoolEvent : uint8 { Acquire, Return, Export };
	}

	// Null Before acquires a pooled root. Two endpoints discard the current
	// owner and acquire its alias. Null After ends the last owner's lifetime.
	// Recording retains both resources; this barrier does not itself order different queues.
	struct FRHITransientAliasingBarrier final
	{
		FRHIResource* Before = nullptr;
		FRHIResource* After = nullptr;
	};
}
