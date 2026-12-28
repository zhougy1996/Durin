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
		bool bCooked = false;
		std::string_view PhysicalPath;
	};

	struct FAssetPackageEncodedClosure
	{
		FByteBuffer PackageBytes;
		FByteBuffer BulkBytes;
	};

	auto EncodeAssetPackageClosure(DPackage* Package, FAssetPackageEncodedClosure& OutClosure,
		const FAssetPackageCaptureOptions& Options) -> ObjectPackage::FPackageWriterResult;

	namespace TaggedPackage
	{
		auto ReadCookSource(const FAssetPackageReadContext& Context, FCookSource& Out)
			-> std::expected<void, UnifiedError::FError>;
		auto DecodeLinker(const FAssetPackageReadContext& Context, ObjectPackage::FLinkerTables& Out,
			ObjectPackage::EExternalBulkPolicy Policy = ObjectPackage::EExternalBulkPolicy::Load)
			-> std::expected<void, UnifiedError::FError>;
		auto ReadLinker(const FAssetPackageReadContext& Context, ObjectPackage::FLinkerTables& Out,
			ObjectPackage::EExternalBulkPolicy Policy = ObjectPackage::EExternalBulkPolicy::Load)
			-> std::expected<void, UnifiedError::FError>;
		auto BulkPayloadId(FXxHash128 Hash) -> FGuid;
		auto CollectBulkEntries(const ObjectPackage::FLinkerTables& Linker) -> std::vector<FPackageBulkDataEntry>;
		// Requires validated tables. Internal edges and editor-only flags are opt-in for Cook.
		// Removed imports may also appear in surviving edges to the same package.
		ENGINE_API auto ExtractReferences(const ObjectPackage::FLinkerTables& Linker, const FAssetPackageFingerprint& Fingerprint,
			std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal = false,
			std::unordered_set<FPackagePath>* OutRemovedImports = nullptr)
			-> std::expected<void, UnifiedError::FError>;
		ENGINE_API auto InspectSchema(IAssetPackageByteSource& Source,
			const FPackagePath& Path, const FReflectionSchemaCatalog& Catalog,
			FPackageSchemaInspection& OutRecord, FPackageSchemaReadStats* OutStats,
			bool bIncludeNestedMigrationEvidence, const FPackageReadCancellationCheck& IsCancelled) -> std::expected<void, Durin::UnifiedError::FError>;
		auto EncodeLinker(const ObjectPackage::FLinkerTables& Linker,
			FAssetPackageEncodedClosure& OutClosure) -> ObjectPackage::FPackageWriterResult;

	}
}
