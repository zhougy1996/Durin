#pragma once

#include "CoreMinimal.h"
#include "ComputeShaderUtils.inl"

namespace Durin::FComputeShaderUtils
{
	inline constexpr uint32 WrappedGroupStride = WRAPPED_GROUP_STRIDE;
#undef WRAPPED_GROUP_STRIDE

	using FGroupCount = std::array<uint32, 3>;

	// Keep the flat dispatch available even on asymmetric devices. A wrapped
	// dimension needs a full stride on every preceding axis.
	constexpr auto GetMaxGroupCountWrapped(FGroupCount Limits) -> uint32
	{
		const auto [X, Y, Z] = Limits;
		if (!X || !Y || !Z) return 0;
		constexpr uint64 Stride = WrappedGroupStride;
		uint64 Capacity = X;
		if (X >= Stride)
		{
			Capacity = std::max(Capacity, Stride * Y);
			if (Y >= Stride) Capacity = std::max(Capacity, Stride * Stride * Z);
		}
		return static_cast<uint32>(std::min<uint64>(Capacity, UINT32_MAX));
	}

	// Padded groups must exit before accessing any per-group input.
	constexpr auto GetGroupCountWrapped(uint64 Groups, FGroupCount Limits) -> std::optional<FGroupCount>
	{
		if (!Groups || Groups > GetMaxGroupCountWrapped(Limits)) return std::nullopt;
		if (Groups <= Limits[0]) return FGroupCount{static_cast<uint32>(Groups), 1, 1};
		constexpr auto Rows = [](uint64 N) { return static_cast<uint32>((N + WrappedGroupStride - 1) / WrappedGroupStride); };
		const uint32 Y = Rows(Groups);
		if (Y <= Limits[1]) return FGroupCount{WrappedGroupStride, Y, 1};
		return FGroupCount{WrappedGroupStride, WrappedGroupStride, Rows(Y)};
	}
}
