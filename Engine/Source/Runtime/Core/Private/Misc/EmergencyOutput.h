#pragma once

#include "Misc/CoreStd.h"

namespace Durin::Private
{
	// One direct attempt, bypassing logger and stdio locks.
	auto WriteEmergency(std::string_view Message) noexcept -> void;
}
