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
#include "AssetPackageDependencyLoadPolicy.h"
#include "Asset/PackageSchema.h"
#include "DObject/PackageFormat.h"
#include "Asset/PackageBulkData.h"
#include "Asset/PackageResource.h"
#include "Asset/PackageEditing.h"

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
		// Retained for all external bulk fields; loading never resolves it globally.
		FPackageResourceHandle BulkResource;
		std::optional<FAssetPackageDependencyLoadPolicy> DependencyLoadPolicy;
		// Keep capture objects out of public package/object lookup. Requires a closed load policy.
		bool bPrivateGraph = false;
		DPackage* ExistingPackage = nullptr;
		const std::unordered_set<DObject*>* ExistingObjects = nullptr;
		// Ordinary loading transfers candidate completion to its component owner.
		std::function<void(std::function<std::expected<void, Durin::UnifiedError::FError>()>, std::function<void()>)> DeferCompletion;
		// Bind validated bulk entries before object construction, using the load's decoded tables.
		std::function<std::expected<void, Durin::UnifiedError::FError>(const FPackageBulkSegmentSummary&,
			std::span<const FPackageBulkDataEntry>, FPackageResourceHandle&)> BindBulkResource;
		std::optional<FXxHash128> MainDigest;

		auto GetMainDigest() const -> FXxHash128
		{
			return MainDigest ? *MainDigest : FXxHash128::HashBuffer(PackageBytes);
		}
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
		auto ReadLinker(const FAssetPackageReadContext& Context, ObjectPackage::FLinkerTables& Out)
			-> std::expected<void, UnifiedError::FError>;
		auto BulkPayloadId(FXxHash128 Hash) -> FGuid;
		auto CollectBulkEntries(const ObjectPackage::FLinkerTables& Linker) -> std::vector<FPackageBulkDataEntry>;
		// Requires validated tables. Internal edges and editor-only flags are opt-in for Cook.
		// Removed imports may also appear in surviving edges to the same package.
		ENGINE_API auto ExtractReferences(const ObjectPackage::FLinkerTables& Linker, const FAssetPackageFingerprint& Fingerprint,
			std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal = false,
			std::unordered_set<FPackagePath>* OutRemovedImports = nullptr)
			-> std::expected<void, UnifiedError::FError>;
		ENGINE_API auto Inspect(const FAssetPackageReadContext& Context,
			FAssetPackageInspection& OutInspection) -> std::expected<void, Durin::UnifiedError::FError>;
		auto Inspect(ObjectPackage::FLinkerTables Linker, const FXxHash128& Digest,
			FAssetPackageInspection& OutInspection) -> std::expected<void, UnifiedError::FError>;
		ENGINE_API auto InspectSchema(IAssetPackageByteSource& Source,
			const FPackagePath& Path, const FReflectionSchemaCatalog& Catalog,
			FPackageSchemaInspection& OutRecord, FPackageSchemaReadStats* OutStats,
			bool bIncludeNestedMigrationEvidence, const FPackageReadCancellationCheck& IsCancelled) -> std::expected<void, Durin::UnifiedError::FError>;
		ENGINE_API auto Load(const FAssetPackageReadContext& Context, DPackage*& OutPackage,
			FAssetLoadReport* OutReport,
			const std::function<std::expected<void, Durin::UnifiedError::FError>(DPackage*)>& OnSkeletonReady,
			const std::function<void(DPackage*)>& OnSkeletonRollback) -> std::expected<void, Durin::UnifiedError::FError>;
		auto EncodeLinker(const ObjectPackage::FLinkerTables& Linker,
			FAssetPackageEncodedClosure& OutClosure) -> ObjectPackage::FPackageWriterResult;
		auto RewriteReferences(ObjectPackage::FLinkerTables& Linker,
			std::span<const FAssetPackageReferenceMapping> Mappings,
			uint64 ExpectedCount) -> std::expected<void, UnifiedError::FError>;
	}
}
