#pragma once

#include "CoreMinimal.h"

#include "ApplicationCoreAPI.h"

namespace Durin
{
	using FModalLoopTickCallback = std::function<void()>;

	// Installs the game-thread callback used by native modal loops. Clear it with
	// nullptr before destroying any objects it references.
	APPLICATIONCORE_API auto SetModalLoopTickCallback(FModalLoopTickCallback Callback) -> void;

	// Requests one continuation frame. A missing callback is an intentional no-op.
	APPLICATIONCORE_API auto RequestModalLoopTick() -> void;
}
