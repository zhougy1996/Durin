#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "Misc/UnifiedError.h"
#include "Yaml/Yaml.h"

namespace Durin::AssetToolsPrivate
{
	// One editor operation reads the active project's YAML once. Missing files stay missing.
	struct FProjectReferences
	{
		FPackagePath DefaultLevel, StartupMap;
		FSoftObjectPath DefaultData;

		auto Read() -> std::expected<void, UnifiedError::FError>;
		auto IsCurrent() const -> bool;
		auto Fixup(std::span<const FPackagePath> Packages, const FTopLevelAssetPath& Selected = {}) -> std::optional<UnifiedError::FError>;

	private:
		std::filesystem::path File;
		std::optional<FByteBuffer> Original;
		FYamlDocument Document;
	};
}
