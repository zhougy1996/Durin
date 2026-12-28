#pragma once

#include "CoreMinimal.h"

namespace Durin::GTAO
{
	struct FRectangle
	{
		uint32 X = 0;
		uint32 Y = 0;
		uint32 Width = 0;
		uint32 Height = 0;

		auto operator==(const FRectangle&) const -> bool = default;
	};
	inline constexpr auto CalculateHalfExtent(uint32 Extent) -> uint32
	{
		return Extent / 2 + Extent % 2;
	}
	inline constexpr auto MapFullRectangleToHalf(FRectangle Rectangle)
		-> FRectangle
	{
		const uint64 EndX = static_cast<uint64>(Rectangle.X) + Rectangle.Width;
		const uint64 EndY = static_cast<uint64>(Rectangle.Y) + Rectangle.Height;
		const uint64 HalfEndX = EndX / 2 + EndX % 2;
		const uint64 HalfEndY = EndY / 2 + EndY % 2;
		const uint32 HalfX = Rectangle.X / 2;
		const uint32 HalfY = Rectangle.Y / 2;
		return {
			HalfX,
			HalfY,
			static_cast<uint32>(HalfEndX - HalfX),
			static_cast<uint32>(HalfEndY - HalfY)};
	}
}
