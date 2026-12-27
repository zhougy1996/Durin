#pragma once
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Asset/CookedAsset.h"

namespace Durin
{
	inline constexpr uint32 MaterialCookedMapSchemaVersion = 20;

	inline constexpr auto MaterialCookedConfigurations = [] {
		std::array<std::pair<ERHIFeatureLevel, EMaterialQualityLevel>, MaterialSupportedConfigurationCount> Keys{};
		size_t Index = 0;
		for (auto Level : SupportedMaterialFeatureLevels)
			for (auto Quality : SupportedMaterialQualityLevels)
				Keys[Index++] = {Level, Quality};
		return Keys;
	}();

	struct FDecodedMaterialMap
	{
		std::shared_ptr<const FMaterialShaderMap> Map;
		std::vector<FMaterialParameterCollectionLayout> Collections;
	};

	// Borrows the bulk read. Opening validates the envelope once, decoding admits one section.
	struct FMaterialCookedMapCodec
	{
		ENGINE_API static auto Open(FByteView Bytes, ECookTargetPlatform Platform)
			-> std::expected<FMaterialCookedMapCodec, std::string>;
		ENGINE_API auto Decode(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
			-> std::expected<FDecodedMaterialMap, std::string>;

#if DURIN_WITH_EDITOR
		ENGINE_API static auto Encode(std::span<const std::shared_ptr<FMaterialResource>> Resources,
			ECookTargetPlatform Platform, FByteBuffer& Bytes) -> std::expected<void, std::string>;
		auto CopyShaderCode(FCookedPlatformData& Context) const -> std::expected<void, std::string>;
#endif

	private:
		static auto SerializeMap(FArchive& Ar, FMaterialShaderMap& Map,
			std::vector<FMaterialParameterCollectionLayout>& Collections) -> void;
		FMaterialCookedMapCodec() = default;
		ECookTargetPlatform Platform;
		std::array<FByteView, MaterialSupportedConfigurationCount> Sections;
	};
}
