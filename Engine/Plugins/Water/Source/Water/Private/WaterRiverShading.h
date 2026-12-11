#pragma once

#include "CoreMinimal.h"
#include "Math/Operations.h"

namespace Durin
{
	// An affine field over the same river triangle that owns the clipped polygon.
	struct FRiverShadingPatch
	{
		FVector2 Origin, GradientB, GradientC;
		std::array<FVector3, 3> DistanceTimeSpeed;
		std::array<FVector2, 3> Directions;

		auto Evaluate(FVector2 XY) const -> std::pair<FVector3, FVector2>
		{
			const auto Delta = XY - Origin;
			const double B = Math::Dot(Delta, GradientB), C = Math::Dot(Delta, GradientC);
			const double A = 1 - B - C;
			return {A * DistanceTimeSpeed[0] + B * DistanceTimeSpeed[1] + C * DistanceTimeSpeed[2],
				A * Directions[0] + B * Directions[1] + C * Directions[2]};
		}
	};
}
