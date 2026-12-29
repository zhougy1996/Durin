#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetToolsPrivate
{
	auto CanDeleteFile(const std::filesystem::path& Path) -> bool;
	auto InspectPotentialCompanionOwner(const FPackageData& Data, bool& OwnsBulk)
		-> std::optional<UnifiedError::FError>;
	auto InspectAssetCompanionFiles(const FPackageData& Data,
		std::vector<std::filesystem::path>& OutFiles) -> std::optional<UnifiedError::FError>;
}
