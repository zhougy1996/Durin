#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"

namespace Durin::GTAO
{
	inline constexpr uint64 BytesPerPixel = 1;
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
	inline constexpr auto CalculateRawTargetBytes(uint32 Width, uint32 Height)
		-> uint64
	{
		const uint64 Pixels = static_cast<uint64>(Width) * Height;
		return Pixels > std::numeric_limits<uint64>::max() / BytesPerPixel
			? std::numeric_limits<uint64>::max()
			: Pixels * BytesPerPixel;
	}
	inline constexpr auto CalculateTargetBytes(uint32 Width, uint32 Height,
		EGroundTruthAmbientOcclusionQuality Quality) -> uint64
	{
		const uint64 RawBytes = CalculateRawTargetBytes(Width, Height);
		if (Quality == EGroundTruthAmbientOcclusionQuality::FullResolution)
		{
			return RawBytes > std::numeric_limits<uint64>::max() / 2
				? std::numeric_limits<uint64>::max()
				: RawBytes * 2;
		}
		const uint64 HalfBytes = CalculateRawTargetBytes(
			CalculateHalfExtent(Width), CalculateHalfExtent(Height));
		return HalfBytes > (std::numeric_limits<uint64>::max() - RawBytes) / 3
			? std::numeric_limits<uint64>::max()
			: RawBytes + HalfBytes * 3;
	}
}
