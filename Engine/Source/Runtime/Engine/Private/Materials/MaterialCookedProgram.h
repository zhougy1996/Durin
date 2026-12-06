#pragma once
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	inline constexpr uint32 MaterialCookedMapSchemaVersion = 2;

	auto EncodeMaterialCookedMaps(std::span<const FMaterialCompilerResult> Results, ECookTargetPlatform Platform,
		FByteBuffer& Bytes) -> std::expected<void, std::string>;
	auto DecodeMaterialCookedMap(FByteView Bytes, ECookTargetPlatform Platform, const FMaterialCompilationConfiguration& Key)
		-> std::expected<FMaterialCompilerResult, std::string>;
}
