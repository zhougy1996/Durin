#pragma once
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Asset/CookedAsset.h"

namespace Durin
{
	class FShaderMapResourceCode;
	inline constexpr uint32 MaterialCookedMapSchemaVersion = 26;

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
		static auto Open(FByteView Bytes, ECookTargetPlatform Platform)
			-> std::expected<FMaterialCookedMapCodec, std::string>;
		auto Decode(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) const
			-> std::expected<FDecodedMaterialMap, std::string>;

#if DURIN_WITH_EDITOR
		static auto Encode(const DMaterialInterface& Owner,
			std::span<const std::shared_ptr<FMaterialResource>> Resources,
			ECookTargetPlatform Platform, std::span<FShaderMapResourceCode> Codes, FByteBuffer& Bytes) -> std::expected<void, std::string>;
		auto ReadShaderReferences(std::span<FShaderMapResourceCode> Codes) const -> std::expected<void, std::string>;
#endif

	private:
		static auto SerializeMaterial(FArchive& Ar, auto& Map, auto& Collections) -> void;
		FMaterialCookedMapCodec() = default;
		ECookTargetPlatform Platform;
		struct FSection
		{
			FByteView Material;
			FByteView ShaderMap;
		};
		std::array<FSection, MaterialSupportedConfigurationCount> Sections;
	};
}
