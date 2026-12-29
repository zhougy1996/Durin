#pragma once

#include "Misc/Name.h"

namespace Durin::Private
{
	// Index totals exclude the backing storage for name entries.
	CORE_API auto GetNameIndexStats() -> FNamePoolStats;
}
