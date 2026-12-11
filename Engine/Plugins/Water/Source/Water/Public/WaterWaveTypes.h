#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectMacros.h"
#include "Math/Vector.h"
#include "WaterAPI.h"
#include "WaterWaveTypes.gen.h"

namespace Durin
{
	inline constexpr uint32 MaxWaterWaves = 16;
	inline constexpr uint32 WaterWaveDataStride = 4;
	inline constexpr uint32 PrimitiveWaterWaves = MaxWaterWaves / 2;
	inline constexpr uint32 WaterWaveInverseIterations = 4;

	struct FWaterWaveParameters
	{
		float Angle = 0;
		float Amplitude = 0;
		float Wavenumber = 0;
	};

	struct FWaterWaveSpectrum
	{
		std::array<FWaterWaveParameters, MaxWaterWaves> Waves;
		float Steepness = 0;
		auto HasWaves() const -> bool
		{
			return std::ranges::any_of(Waves, [](const auto& Wave) { return Wave.Amplitude != 0; });
		}
	};

	DSTRUCT()
	struct FWaterWave
	{
		GENERATED_BODY()
		DPROPERTY(Edit)
		FVector2 Direction{1, 0};
		DPROPERTY(Edit)
		float AmplitudeRatio = 0;
		DPROPERTY(Edit)
		float WavenumberRatio = 1;
	};
}
