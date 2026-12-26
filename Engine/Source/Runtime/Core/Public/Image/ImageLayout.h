#pragma once

#include "Misc/CoreTypes.h"
#include "Misc/CoreStd.h"

namespace Durin::Image
{
	struct FImageBlock
	{
		uint32 Size = 1;
		uint32 Bytes = 0;
	};

	struct FImageExtent
	{
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 Depth = 1;
		uint32 SliceCount = 1;

		// Depth counts volume planes. Array layers and cube faces stay constant.
		constexpr auto NextMip() const -> FImageExtent
		{
			return {std::max(1u, Width / 2), std::max(1u, Height / 2),
				std::max(1u, Depth / 2), SliceCount};
		}
	};

	struct FTightImageLayout
	{
		uint64 BlocksWide = 0;
		uint64 BlocksHigh = 0;
		uint64 RowPitch = 0;
		uint64 SlicePitch = 0;
		uint64 TotalBytes = 0;
		uint64 EndOffset = 0;
	};

	// One tightly packed mip. File padding and GPU alignment belong to their callers.
	// An empty result indicates invalid geometry or an unrepresentable byte range.
	[[nodiscard]] constexpr auto GetTightImageLayout(FImageBlock Block, FImageExtent Extent,
		uint64 Offset = 0) -> FTightImageLayout
	{
		if (!Block.Size || !Block.Bytes || !Extent.Width || !Extent.Height || !Extent.Depth || !Extent.SliceCount)
			return {};

		// Each count and the block byte size fit in 32 bits, so their pairwise products fit in 64.
		const uint64 Wide = 1u + (Extent.Width - 1) / Block.Size;
		const uint64 High = 1u + (Extent.Height - 1) / Block.Size;
		const uint64 Row = Wide * Block.Bytes;
		const uint64 Planes = uint64(Extent.Depth) * Extent.SliceCount;
		constexpr uint64 Max = std::numeric_limits<uint64>::max();
		if (High > Max / Row) return {};
		const uint64 Slice = Row * High;
		if (Planes > (Max - Offset) / Slice) return {};
		const uint64 Total = Slice * Planes;
		return {Wide, High, Row, Slice, Total, Offset + Total};
	}
}
