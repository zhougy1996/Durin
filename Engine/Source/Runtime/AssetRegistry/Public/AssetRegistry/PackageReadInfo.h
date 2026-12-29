#pragma once

#include "CoreMinimal.h"
#include "AssetRegistryAPI.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	struct FPackageData;

	struct FPackageReadInfo
	{
		std::string PhysicalPath;
		uintmax_t FileSize;
	};

	// Hold only for callback-free package admission or publication. Keep I/O outside.
	// Do not call other registry operations while this scope owns the read lock.
	class FPackageSourceReadScope
	{
	public:
		ASSETREGISTRY_API FPackageSourceReadScope();
		FPackageSourceReadScope(const FPackageSourceReadScope&) = delete;
		auto operator=(const FPackageSourceReadScope&) -> FPackageSourceReadScope& = delete;
		ASSETREGISTRY_API auto GetRevision() const -> uint64;
		ASSETREGISTRY_API auto Matches(const FPackageData& Expected) const -> bool;
		ASSETREGISTRY_API auto FindExternalNonSoftReferencer(const FPackagePath& Target,
			const std::unordered_set<FPackagePath>& Selection) const -> std::optional<FPackagePath>;
		ASSETREGISTRY_API auto Matches(const FPackagePath& Path, std::string_view File) const -> bool;
	private:
		std::shared_lock<std::shared_mutex> Lock;
	};

	ASSETREGISTRY_API auto FindPackageReadInfo(const FPackagePath& Path,
		std::vector<FPackagePath>* DependencyHints = nullptr) -> std::optional<FPackageReadInfo>;
}
