#pragma once

#include "CoreMinimal.h"
#include "WaterBodyComponent.h"

namespace Durin
{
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
