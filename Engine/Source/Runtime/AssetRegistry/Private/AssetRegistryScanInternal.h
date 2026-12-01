#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/PackageHeader.h"
#include "AssetRegistryCacheInternal.h"

namespace Durin::AssetPrivate
{
	struct FAssetRegistryScanCandidate
	{
		std::unordered_map<FPackagePath, FPackageData> Assets;
		std::vector<FRegistryCacheEntry> CacheEntries;
		std::vector<FPackagePath> ReparsedPackages;
		FAssetRegistryScanStats Stats;
		std::vector<FAssetRegistryResult> Errors;
		std::string CacheWarning;
	};

	auto QueueRescannedAssetUpdates(const FAssetRegistryScanCandidate& Candidate) -> void;

	auto ScanMountedAssetMetadata(
		EAssetRegistryScanMode Mode,
		FAssetRegistryScanCandidate& OutCandidate) -> void;
}
