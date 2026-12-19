#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetToolsPrivate
{
	auto CanDeleteFile(const std::filesystem::path& Path) -> bool;
	// Filter by the package sibling path before opening the current package header.
	auto MayOwnCompanionInRoots(const FPackageData& Data,
		std::span<const std::filesystem::path> NormalizedRoots) -> bool;
	auto InspectAssetCompanionFiles(const FPackageData& Data,
		std::vector<std::filesystem::path>& OutFiles) -> std::optional<UnifiedError::FError>;
}
