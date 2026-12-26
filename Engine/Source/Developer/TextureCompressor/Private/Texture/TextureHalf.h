#pragma once

#include "CoreMinimal.h"

namespace Durin::TextureCompressorPrivate
{
	inline auto HalfToFloat(uint16 Half) -> float
	{
		const uint32 Sign = static_cast<uint32>(Half & 0x8000u) << 16;
		uint32 Exponent = (Half >> 10) & 0x1fu;
		uint32 Mantissa = Half & 0x3ffu;
		uint32 Bits = 0;
		if (Exponent == 0)
		{
			if (Mantissa == 0) Bits = Sign;
			else
			{
				int32 Shift = 0;
				while ((Mantissa & 0x400u) == 0) { Mantissa <<= 1; ++Shift; }
				Mantissa &= 0x3ffu;
				Bits = Sign | static_cast<uint32>(127 - 14 - Shift) << 23
					| Mantissa << 13;
			}
		}
		else if (Exponent == 31) Bits = Sign | 0x7f800000u | Mantissa << 13;
		else Bits = Sign | (Exponent + 112u) << 23 | Mantissa << 13;
		return std::bit_cast<float>(Bits);
	}

	inline auto FloatToHalf(float Value) -> uint16
	{
		const uint32 Bits = std::bit_cast<uint32>(Value);
		const uint32 Sign = (Bits >> 16) & 0x8000u;
		const uint32 Mantissa = Bits & 0x7fffffu;
		const int32 Exponent = static_cast<int32>((Bits >> 23) & 0xffu) - 127 + 15;
		if (Exponent <= 0)
		{
			if (Exponent < -10) return static_cast<uint16>(Sign);
			const uint32 Normalized = Mantissa | 0x800000u;
			const uint32 Shift = static_cast<uint32>(14 - Exponent);
			const uint32 Rounded = (Normalized + ((1u << (Shift - 1)) - 1u)
				+ ((Normalized >> Shift) & 1u)) >> Shift;
			return static_cast<uint16>(Sign | Rounded);
		}
		if (Exponent >= 31) return static_cast<uint16>(Sign | 0x7c00u);
		uint32 RoundedMantissa = Mantissa + 0xfffu + ((Mantissa >> 13) & 1u);
		uint32 EncodedExponent = static_cast<uint32>(Exponent);
		if (RoundedMantissa & 0x800000u)
		{
			RoundedMantissa = 0;
			if (++EncodedExponent >= 31) return static_cast<uint16>(Sign | 0x7c00u);
		}
		return static_cast<uint16>(Sign | EncodedExponent << 10
			| (RoundedMantissa >> 13));
	}
}
