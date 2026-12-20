#pragma once

#include "CoreMinimal.h"

#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/Class.h"
#include "DObject/AssetPath.h"
#include "Engine/World.h"
#include "Misc/UnifiedError.h"

namespace Durin::Private
{
	inline auto ResolveLevelWorld(const FPackageData& Package, FSoftObjectPath& OutLevelPath) -> std::expected<void, UnifiedError::FError>
	{
		if (!IsMapEntry(Package.PackageFlags))
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidPackageType,
				"Map entry requires a non-generated World package."});
		const FAssetData* World = nullptr;
		for (const FAssetData& Asset : Package.TopLevelAssets)
		{
			DClass* AssetClass = FindClassByQualifiedName(FName(Asset.AssetClassName));
			if (!AssetClass)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::UnknownClass, std::format("The default-level package '{}' contains the unknown top-level class '{}'.",
					Package.PackagePath.ToString(), Asset.AssetClassName)});
			if (!AssetClass->IsChildOf(DWorld::StaticClass())) continue;
			if (World)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidPackageType, "Multiple top-level Worlds."});
			World = &Asset;
			if (!Asset.AssetPath.IsValid())
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile, "The default-level package contains an invalid map World object path."});
		}

		if (!World)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::TypeMismatch, std::format("The package '{}' requires a top-level World asset.",
				Package.PackagePath.ToString())});

		OutLevelPath = FSoftObjectPath(World->AssetPath);
		return {};
	}
}
