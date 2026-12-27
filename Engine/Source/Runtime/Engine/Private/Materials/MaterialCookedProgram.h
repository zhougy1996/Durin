#pragma once
#include "Materials/MaterialInterface.h"
#include "Asset/CookedAsset.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	inline constexpr uint32 MaterialCookedMapSchemaVersion = 16;

	ENGINE_API auto EncodeMaterialCookedMaps(std::span<const std::shared_ptr<FMaterialResource>> Resources, ECookTargetPlatform Platform,
		FByteBuffer& Bytes) -> std::expected<void, std::string>;
	ENGINE_API auto DecodeMaterialCookedMap(FByteView Bytes, ECookTargetPlatform Platform, const FMaterialCompilationConfiguration& Key,
		std::vector<FMaterialParameterCollectionLayout>& OutCollections, std::string& OutError) -> std::shared_ptr<const FMaterialShaderMap>;
}
