#pragma once

#include "CoreAPI.h"

namespace Durin
{
	// Required process services cannot recover or run normal shutdown after a partial startup.
	[[noreturn]] CORE_API auto ExitOnStartupFailure(const char* System, const char* Reason) noexcept -> void;

	// For terminal paths that already reported the failure and cannot safely use the logger.
	[[noreturn]] CORE_API auto ExitProcessImmediately() noexcept -> void;
}
