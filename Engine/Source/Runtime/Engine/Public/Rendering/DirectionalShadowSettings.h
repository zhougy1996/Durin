#pragma once

#include "CoreMinimal.h"

namespace Durin::DirectionalShadow
{
	inline constexpr uint32 MaxCascades = 3;
	inline constexpr double DefaultDistance = 256.0;
	inline constexpr double MinDistance = 1.0;
	inline constexpr double MaxDistance = 4096.0;
	inline constexpr float DefaultDistribution = 3.0f;
	inline constexpr float DefaultTransition = 0.1f;

	inline auto NormalizeDistribution(float Ratio) -> float
	{
		return std::isfinite(Ratio) ? std::clamp(Ratio, 1.0f, 4.0f) : DefaultDistribution;
	}

	inline auto NormalizeTransition(float Fraction) -> float
	{
		return std::isfinite(Fraction) ? std::clamp(Fraction, 0.0f, 0.3f) : DefaultTransition;
	}

	inline auto ClampCascades(uint32 Count) -> uint32
	{
		return std::clamp(Count, 1u, MaxCascades);
	}

	inline auto NormalizeDistance(double Distance) -> double
	{
		return std::isfinite(Distance) && Distance > 0.0
			? std::clamp(Distance, MinDistance, MaxDistance) : DefaultDistance;
	}

	inline auto NormalizeContactLength(float Length) -> float
	{
		return std::isfinite(Length) && Length > 0.0f ? Length : 0.0f;
	}
}
