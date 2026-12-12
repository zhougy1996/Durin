#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"

namespace Durin::WaterSurfaceData
{
	inline constexpr uint32 WaterBodyIndex = 0; // Primitive Custom Data, zero means no water.

	// Shared by Water Zone mesh generation and material expressions.
	enum : uint32
	{
		ZoneXY,
		SteepnessAndTravelTime,
		DistanceAndSpeed,
		TangentFlow,
		UVCount
	};

	inline constexpr uint8 Steepness = 0, TravelTime = 1;
	inline constexpr uint8 Distance = 0, Speed = 1;

	// UByte4N vertex color. White is the default outside river mouths.
	inline constexpr uint8 OceanWeight = 0, OutsideMouth = 3;
	inline constexpr std::array<uint8, 2> GradientChannels{1, 2};
	inline constexpr float GradientZero = 128.f / 255.f;
	inline constexpr float GradientScale = 1.f / 8.f;

	inline auto PackMouth(float Ocean, FVector2f Gradient) -> FVector4f
	{
		FVector4f Color(0.f);
		Color[OceanWeight] = Ocean;
		Color[GradientChannels[0]] = Gradient.x * GradientScale + GradientZero;
		Color[GradientChannels[1]] = Gradient.y * GradientScale + GradientZero;
		Color[OutsideMouth] = 0.f;
		return Color;
	}
}
