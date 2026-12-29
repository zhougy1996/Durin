#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/PackageHeader.h"

namespace Durin
{
	// Rebuilds catalog and reference projections from mounted packages, publishes
	// the complete pair against the captured revision, and refreshes the registry cache.
	ASSETREGISTRY_API auto RefreshAssetRegistry(
		EAssetRegistryScanMode Mode = EAssetRegistryScanMode::Incremental)
		-> FAssetCatalogRefreshResult;
}
