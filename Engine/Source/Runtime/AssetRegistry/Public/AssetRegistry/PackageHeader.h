#pragma once

#include "CoreMinimal.h"

#include "AssetRegistryAPI.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/PackageFormat.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	struct FAssetPackageHeader
	{
		ASSETREGISTRY_API static auto FromMetadata(ObjectPackage::FPackageMetadata Registry) -> FAssetPackageHeader;

		FPackagePath PackagePath;
		std::vector<FAssetData> TopLevelAssets;
		EPackageFlags PackageFlags = EPackageFlags::None;
		uint32 FormatVersion = 0;
		std::vector<FPackagePath> Dependencies;
		std::vector<FPackagePath> SoftDependencies;
		std::vector<FPackagePath> BuildDependencies;
		std::vector<std::string> SearchableNames;
		uint64 ObjectCount = 0;
		uint64 BulkSegmentExtent = 0;
		FXxHash128 BulkSegmentDigest;
		FPackageSourceMetadata SourceMetadata;
		uint64 BytesRead = 0;
		uint64 FileBytesRead = 0;
	};

	// Reads only the bounded DAST front matter required by persistent metadata
	// discovery. This never constructs or loads package objects.
	ASSETREGISTRY_API auto ReadAssetPackageHeader(
		std::string_view PhysicalPath,
		const FPackagePath& PackagePath,
		FAssetPackageHeader& OutHeader) -> FAssetRegistryResult;

	// Supplies the mounted identity and exact raw-bulk extent required by DAST Registry validation.
	ASSETREGISTRY_API auto ReadAssetPackageHeaderBytes(
		FByteView FrontMatter,
		uint64 PhysicalFileBytes,
		uint64 PhysicalBulkBytes,
		const FPackagePath& PackagePath,
		FAssetPackageHeader& OutHeader, std::optional<bool> ExpectedCooked = {}) -> FAssetRegistryResult;
}
