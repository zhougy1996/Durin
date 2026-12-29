#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetToolsPrivate
{
	auto CanDeleteFile(const std::filesystem::path& Path) -> bool;
	auto InspectAssetCompanionFiles(const FPackageData& Data,
		std::vector<std::filesystem::path>& OutFiles) -> std::optional<UnifiedError::FError>;
}
