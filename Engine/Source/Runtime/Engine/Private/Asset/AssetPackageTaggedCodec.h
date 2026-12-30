#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Hash/XxHash.h"
#include "Misc/Guid.h"
#include "Asset/LoadErrors.h"
#include "AssetRegistry/PackageTypes.h"

#include "EngineAPI.h"
#include "AssetSubsystemFwd.h"
#include "AssetPackageCaptureOptions.h"
#include "Asset/PackageSchema.h"
#include "DObject/PackageFormat.h"
#include "Asset/PackageBulkData.h"
#include "Asset/PackageResource.h"

namespace Durin { struct FCookSource; }

namespace Durin::ObjectPackage
{
	class FLinkerTables;
	class FPackageLoadImage;
}

namespace Durin::AssetPrivate
{
	class IAssetPackageByteSource;

	struct FAssetPackageReadContext
	{
		FByteView PackageBytes;
		FByteView BulkBytes;
		FPackagePath PackagePath;
		uint64 PhysicalBulkBytes = 0;
		bool bResourceBackedBulk = false;
		std::string_view PhysicalPath;
		std::vector<FPackageBulkDataEntry>* OutBulkEntries = nullptr;
		uint64* OutRetainedBytes = nullptr; // Resource-backed metadata reads only.
	};

	namespace TaggedPackage
	{
		auto ReadCookSource(const FAssetPackageReadContext& Context, FCookSource& Out)
			-> std::expected<void, UnifiedError::FError>;
		auto ReadLoadImage(const FSharedByteBuffer& Bytes, const FAssetPackageReadContext& Context, ObjectPackage::FPackageLoadImage& Out)
			-> std::expected<void, UnifiedError::FError>;
		auto ValidateBytes(const FAssetPackageReadContext& Context) -> std::expected<void, UnifiedError::FError>;
		auto ReadLinker(const FAssetPackageReadContext& Context, ObjectPackage::FLinkerTables& Out,
			ObjectPackage::EExternalBulkPolicy Policy = ObjectPackage::EExternalBulkPolicy::Load)
			-> std::expected<void, UnifiedError::FError>;
		auto BulkPayloadId(FXxHash128 Hash) -> FGuid;
		// Requires validated tables. Internal edges and editor-only flags are opt-in for Cook.
		ENGINE_API auto ExtractReferences(const ObjectPackage::FLinkerTables& Linker, const FAssetPackageFingerprint& Fingerprint,
			std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal = false)
			-> std::expected<void, UnifiedError::FError>;
		ENGINE_API auto InspectSchema(IAssetPackageByteSource& Source,
			const FPackagePath& Path, const FReflectionSchemaCatalog& Catalog,
			FPackageSchemaInspection& OutRecord, FPackageSchemaReadStats* OutStats,
			bool bIncludeNestedMigrationEvidence, const FPackageReadCancellationCheck& IsCancelled) -> std::expected<void, Durin::UnifiedError::FError>;
	}
}
