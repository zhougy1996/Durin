#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageSerialization.h"
#include "DObject/PackagePersistence.h"
#include "AssetRegistry/PackageHeader.h"

namespace Durin::AssetPrivate
{
	auto BuildSavedAssetMetadata(const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, uintmax_t FileSize,
		std::filesystem::file_time_type LastWriteTime) -> FPackageData;

	auto ValidatePackageSaveAdmission(const FPackagePath& Path) -> FSavePackageResult;

	auto PublishSavedPackage(DPackage* Package, const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, const FFilePublicationStamp& Stamp) -> void;
}
