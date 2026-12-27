#pragma once
#include "Materials/MaterialInterface.h"
#include "Asset/CookedAsset.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	inline constexpr uint32 MaterialCookedMapSchemaVersion = 12;

	auto EncodeMaterialCookedMaps(std::span<const std::shared_ptr<FMaterialResource>> Resources, ECookTargetPlatform Platform,
		FByteBuffer& Bytes) -> std::expected<void, std::string>;
	auto DecodeMaterialCookedMap(FByteView Bytes, ECookTargetPlatform Platform, const FMaterialCompilationConfiguration& Key,
		std::vector<FMaterialParameterCollectionLayout>& OutCollections, std::string& OutError) -> std::shared_ptr<const FMaterialShaderMap>;
}
