#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Convert RRGGBB or RRGGBBAA to a Mona AABBGGRR tint without gamma conversion.
	inline auto ParseMonaTint(std::string_view Value) -> std::optional<uint32>
	{
		if (Value.starts_with('#')) Value.remove_prefix(1);
		if (Value.size() != 6 && Value.size() != 8) return std::nullopt;
		uint32 Packed = 0;
		const auto End = Value.data() + Value.size();
		const auto [Next, Error] = std::from_chars(Value.data(), End, Packed, 16);
		if (Error != std::errc{} || Next != End) return std::nullopt;
		if (Value.size() == 6) Packed = (Packed << 8) | 0xff;
		return (Packed >> 24) | ((Packed >> 8) & 0xff00) | ((Packed << 8) & 0xff0000) | (Packed << 24);
	}

	inline auto ParseMonaColor(std::string_view Value) -> std::optional<FVector4f>
	{
		const auto Tint = ParseMonaTint(Value);
		if (!Tint) return std::nullopt;
		const uint32 Packed = *Tint;
		constexpr float Unit = 1.f / 255.f;
		return FVector4f{(Packed & 255) * Unit, ((Packed >> 8) & 255) * Unit,
			((Packed >> 16) & 255) * Unit, (Packed >> 24) * Unit};
	}
}
