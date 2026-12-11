#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMeshResources.h"
#include "WaterZone.h"

namespace Durin
{
	class DWaterBodyComponent;
	struct FWaterTileData
	{
		FVector3 Origin{0};
		std::unique_ptr<FStaticMeshRenderData> Geometry;
		FWaterWaveLanes PrimitiveWaves{}, InstanceWaves{};
	};

	auto ValidateWaterZoneSettings(const FWaterZoneSettings& Settings) -> bool;
	auto BuildWaterZoneMesh(const FWaterZoneSettings& Settings, FVector2 Center,
		std::span<const DWaterBodyComponent* const> Bodies) -> std::expected<std::vector<FWaterTileData>, std::string>;
}
