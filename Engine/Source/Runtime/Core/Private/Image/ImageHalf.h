#pragma once

#include "Misc/CoreTypes.h"
#include "Misc/CoreStd.h"

namespace Durin::Image
{
	inline auto FloatToHalf(float Value) -> uint16
	{
		const uint32 Bits = std::bit_cast<uint32>(Value);
		const uint16 Sign = static_cast<uint16>((Bits >> 16) & 0x8000u);
		const uint32 Mantissa = Bits & 0x7fffffu;
		const int32 Exponent = static_cast<int32>((Bits >> 23) & 0xffu) - 127 + 15;
		if (Exponent <= 0)
		{
			if (Exponent < -10) return Sign;
			const uint32 Shifted = (Mantissa | 0x800000u) >> (1 - Exponent);
			return static_cast<uint16>(Sign | ((Shifted + 0x1000u) >> 13));
		}
		if (Exponent >= 31)
			return static_cast<uint16>(Sign | (Mantissa == 0 ? 0x7c00u : 0x7e00u));
		return static_cast<uint16>(Sign | (static_cast<uint32>(Exponent) << 10)
			| ((Mantissa + 0x1000u) >> 13));
	}
}
