#pragma once

#include "CoreMinimal.h"
#include "WaterBodyComponent.h"

namespace Durin
{
	// The local vertex factory supplies the packed UByte4N color stream as floats.
	inline constexpr float WaterMouthGradientZero = 128.f / 255.f;
	inline constexpr float WaterMouthGradientScale = 1.f / 8.f;

	struct FWaterMouthWeight
	{
		double Ocean = 0;
		FVector2 Gradient{0};
	};

	struct FWaterMouth
	{
		const DRiverBodyComponent* River;
		double Width;
		double OceanHeight;
		FWaterWaveSpectrum Waves;
		std::vector<std::pair<FVector2, FVector2>> ContactEdges;

		auto Evaluate(FVector2 XY) const -> FWaterMouthWeight;
		auto BlendBase(FWaterBodySample& Sample, const FWaterMouthWeight& Weight) const -> void;
	};

	struct FWaterMouths
	{
		std::vector<FWaterMouth> Entries;
		auto Find(const DWaterBodyComponent* River) const -> const FWaterMouth*;
	};

	auto BuildWaterMouths(std::span<const DWaterBodyComponent* const> OrderedBodies) -> FWaterMouths;
}
