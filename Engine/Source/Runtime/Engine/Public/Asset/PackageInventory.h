#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Asset/References.h"
#include "AssetRegistry/PackageHeader.h"
#include "DObject/PackageBulkStorage.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	// Validate an in-memory package and its companion without constructing exports.
	ENGINE_API auto ValidateAssetPackageBytes(
		FByteView Bytes,
		const FPackagePath& PackagePath,
		FByteView BulkBytes = {}
	) -> std::expected<void, Durin::UnifiedError::FError>;

	// One validated disk snapshot. Export IDs are one-based indices. Identity
	// audits can still report exports when reflected reference binding fails.
	struct FAssetPackageInventory
	{
		struct FExport
		{
			uint64 OuterId;
			std::string ObjectName;
			std::string ClassName;
			std::string ObjectPath;
		};
		FAssetPackageHeader Header;
		std::vector<FExport> Exports;
		std::vector<FAssetReferenceEdge> References;
		std::optional<UnifiedError::FError> ReferenceError;
	};

	ENGINE_API auto ReadAssetPackageInventory(std::string_view PhysicalPath,
		const FPackagePath& PackagePath, bool bIncludeInternal = false)
		-> std::expected<FAssetPackageInventory, UnifiedError::FError>;

	// Unlike the bounded Registry read, validate all exports and companion bytes.
	// Optional storage results carry verified external bytes for duplicate checks.
	ENGINE_API auto ReadValidatedAssetPackageHeader(std::string_view PhysicalPath,
		const FPackagePath& PackagePath, std::vector<FPackageBulkStoragePayload>* OutStorage = nullptr)
		-> std::expected<FAssetPackageHeader, UnifiedError::FError>;
}
