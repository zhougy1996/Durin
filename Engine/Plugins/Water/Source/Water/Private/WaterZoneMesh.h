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
		uint32 WaterBodyIndex = 0;
	};

	struct FWaterZoneMesh
	{
		std::vector<FWaterTileData> Tiles;
		std::vector<FVector4f> WaterData;
	};

	auto ValidateWaterZoneSettings(const FWaterZoneSettings& Settings) -> bool;
	auto BuildWaterZoneMesh(const FWaterZoneSettings& Settings, FVector2 Center,
		std::span<const DWaterBodyComponent* const> Bodies) -> std::expected<FWaterZoneMesh, std::string>;
}
