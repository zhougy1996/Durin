#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"


#include "EngineAPI.h"
#include "AssetRegistry/References.h"
#include "AssetRegistry/PackageTypes.h"
#include "AssetRegistry/Catalog.h"

namespace Durin
{
	struct FAssetReferenceEdge;
	ENGINE_API auto AssetReferenceLess(const FAssetReferenceEdge& Left,
		const FAssetReferenceEdge& Right) -> bool;

	struct FAssetReferenceStoreCapture;
	enum class EAssetReferenceRouteKind : uint8
	{
		FixedArray,
		ArrayElement,
		MapValue,
		StructField
	};

	struct FAssetReferenceRouteSegment
	{
		EAssetReferenceRouteKind Kind = EAssetReferenceRouteKind::FixedArray;
		uint64 Index = 0;
		FByteBuffer MapKeyToken;
		std::string DeclaringType;
		std::string FieldName;

		auto operator==(const FAssetReferenceRouteSegment&) const -> bool = default;
	};

	// Transient exact object/property occurrence used only by explicit Engine tooling.
	struct FAssetReferenceEdge
	{
		FPackagePath SourcePackage;
		FAssetPackageFingerprint SourceFingerprint;
		uint64 SourceObjectId = 0;
		std::string SourceClass;
		std::string DeclaringType;
		std::string FieldName;
		EAssetReferenceKind Kind = EAssetReferenceKind::HardObject;
		std::string ExpectedClass;
		FSoftObjectPath TargetPath;
		std::vector<FAssetReferenceRouteSegment> Route;
		std::string DisplayRoute;
		// Populated for Cook admission when internal references are requested.
		bool bEditorOnly = false;

		auto operator==(const FAssetReferenceEdge&) const -> bool = default;
	};

	// One validated disk snapshot. An empty edge list still identifies the file.
	struct FAssetPackageReferences
	{
		FAssetPackageFingerprint Fingerprint;
		std::vector<FAssetReferenceEdge> Edges;
	};

	// Excludes internal exports. No objects are loaded.
	ENGINE_API auto ReadAssetPackageReferences(std::string_view PhysicalPath, const FPackagePath& PackagePath)
		-> std::expected<FAssetPackageReferences, UnifiedError::FError>;

	// Includes internal targets. An unreadable package has no result and blocks deletion.
	ENGINE_API auto ReadAssetPackageHardTargets(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		const std::unordered_set<FTopLevelAssetPath>& ExcludedOwners)
		-> std::optional<std::unordered_set<FTopLevelAssetPath>>;

	ENGINE_API auto BuildCookReachability(
		std::span<const FPackagePath> Roots,
		std::vector<FPackagePath>& OutPackages
	) -> std::expected<void, Durin::UnifiedError::FError>;
	ENGINE_API auto BuildCookReachability(
		const FAssetRegistrySnapshot& RegistrySnapshot,
		std::span<const FPackagePath> Roots,
		std::vector<FPackagePath>& OutPackages
	) -> std::expected<void, Durin::UnifiedError::FError>;
	// Uses owned external roots without invoking providers. Still inspects current
	// package files and reflected types; this is not a pure Registry query.
	ENGINE_API auto BuildCookReachability(
		const FAssetRegistrySnapshot& RegistrySnapshot,
		const FAssetReferenceStoreCapture& ExternalRoots,
		std::span<const FPackagePath> Roots,
		std::vector<FPackagePath>& OutPackages
	) -> std::expected<void, Durin::UnifiedError::FError>;
} // namespace Durin
