#pragma once

#include "CoreMinimal.h"
#include "AssetRegistryAPI.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	// A read needs the catalog generation and file location, not the asset tags.
	struct FPackageReadInfo
	{
		uint64 Revision;
		std::string PhysicalPath;
		uintmax_t FileSize;
	};

	ASSETREGISTRY_API auto FindPackageReadInfo(const FPackagePath& Path,
		std::vector<FPackagePath>* DependencyHints = nullptr) -> std::optional<FPackageReadInfo>;
}
