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
	inline auto ResolveLevelWorld(const FPackagePath& PackagePath, std::span<const FAssetData> TopLevelAssets,
		FSoftObjectPath& OutLevelPath) -> std::expected<void, UnifiedError::FError>
	{
		FSoftObjectPath LevelPath;
		uint32 LevelCount = 0;
		for (const FAssetData& Asset : TopLevelAssets)
		{
			DClass* AssetClass = FindClassByQualifiedName(FName(Asset.AssetClassName));
			if (!AssetClass)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::UnknownClass, std::format("The default-level package '{}' contains the unknown top-level class '{}'.",
					PackagePath.ToString(), Asset.AssetClassName)});
			if (!AssetClass->IsChildOf(DWorld::StaticClass())) continue;
			++LevelCount;
			if (!Asset.AssetPath.IsValid())
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile, "The default-level package contains an invalid map World object path."});
			LevelPath = FSoftObjectPath(Asset.AssetPath);
		}

		if (LevelCount == 0)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::TypeMismatch, std::format("The package '{}' requires a top-level World asset.",
				PackagePath.ToString())});
		if (LevelCount > 1)
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidPackageType, std::format("The package '{}' contains multiple top-level World assets; a default-level package must contain exactly one.",
				PackagePath.ToString())});

		OutLevelPath = std::move(LevelPath);
		return {};
	}
}
