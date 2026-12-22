#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Generation and spatial queries share the same floor and projection rules.
	struct FWorldPartitionGrid
	{
		using FCoordinate = std::array<int32, 3>;

		FVector3 Origin;
		double Size;
		bool bIs2D;

		auto operator==(const FWorldPartitionGrid&) const -> bool = default;

		auto Coordinate(const FVector3& Position) const -> std::optional<FCoordinate>
		{
			if (!std::isfinite(Size) || Size <= 0.) return std::nullopt;
			FCoordinate Result{};
			for (int Axis = 0; Axis < (bIs2D ? 2 : 3); ++Axis)
			{
				const double Value = std::floor((Position[Axis] - Origin[Axis]) / Size);
				if (!(Value >= INT32_MIN && Value <= INT32_MAX)) return std::nullopt;
				Result[Axis] = static_cast<int32>(Value);
			}
			return Result;
		}

		auto DistanceToBounds(const FVector3& Position, const FVector3& Min, const FVector3& Max) const -> double
		{
			const auto Delta = Position - glm::clamp(Position, Min, Max);
			return bIs2D ? std::hypot(Delta.x, Delta.y) : std::hypot(Delta.x, Delta.y, Delta.z);
		}
	};
}
