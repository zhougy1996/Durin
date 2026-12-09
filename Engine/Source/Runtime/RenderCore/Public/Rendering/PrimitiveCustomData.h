#pragma once

#include "CoreMinimal.h"

#include "Math/Box.h"
#include "Math/Operations.h"

namespace Durin
{
	// Shared producer/renderer values; deliberately independent of Engine objects.
	inline constexpr uint32 PrimitiveCustomDataFloatCount = 32;

	struct FPrimitiveCustomData
	{
		std::array<float, PrimitiveCustomDataFloatCount> Values{};
		auto Set(uint32 First, std::span<const float> Input) -> bool
		{
			if (Input.empty() || First >= Values.size() || Input.size() > Values.size() - First
				|| std::ranges::any_of(Input, [](float Value) { return !std::isfinite(Value); })) return false;
			auto Candidate = Values;
			for (size_t Index = 0; Index < Input.size(); ++Index)
				Candidate[First + Index] = Input[Index] == 0.f ? 0.f : Input[Index];
			Values = Candidate;
			return true;
		}
		auto IsValid() const -> bool
		{
			return std::ranges::all_of(Values, [](float Value) { return std::isfinite(Value); });
		}
		auto operator==(const FPrimitiveCustomData&) const -> bool = default;
	};
	static_assert(sizeof(FPrimitiveCustomData) == 128);

	inline auto TransformPrimitiveBounds(const FBox& Bounds, const FMatrix& Transform) -> FBox
	{
		FBox Result;
		if (!Bounds.bIsValid) return Result;
		for (uint32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector3 Point((Corner & 1) ? Bounds.Max.x : Bounds.Min.x,
				(Corner & 2) ? Bounds.Max.y : Bounds.Min.y, (Corner & 4) ? Bounds.Max.z : Bounds.Min.z);
			Result.AddPoint(FVector3(Transform * FVector4(Point, 1.0)));
		}
		return Result;
	}
}
