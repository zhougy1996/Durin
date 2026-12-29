#pragma once

#include "CoreMinimal.h"

namespace Durin::GTAO
{
	inline constexpr auto CalculateHalfExtent(uint32 Extent) -> uint32
	{
		return Extent / 2 + Extent % 2;
	}
}
