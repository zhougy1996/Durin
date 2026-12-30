#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "CoreDObjectAPI.h"
#include "DObject/PackageFormat.h"
#include "DObject/ObjectKey.h"
#include "DObject/Archive.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/Property.h"
#include "DObject/PackageSaveOverrides.h"

namespace Durin
{
	class DPackage;
	class ITargetPlatform;
	enum class EPackageCaptureReason : uint8
	{
		None,
		RawOutsideField,
		BulkMetadata,
		BulkAlignment,
		BulkLimit,
		BulkOutsideValue,
		ReferenceOutsideObject,
		InvalidHardReference,
		SoftPathLimit,
		ObjectOutsideGraph,
		OuterOutsideGraph,
		FieldOutsideObject,
		ValueOutsideField,
		ValueManifest = 14,
		ObjectTopology,
		AssetIdentity = 17,
		PackageType,
		MissingAssets,
		CookTarget,
		PackagePath,
		ClassDefaults,
		OverrideOutsideGraph,
		OmittedAsset,
		SelectionMutation,
		CookGraph,
		MissingChildType = 33,
		InvalidFieldType,
		ReplacementValue,
		ArchiveFailure,
		DefaultObjectGraphFailure,
		MissingStructDefault,
		UnsupportedIdentity,
	};
	struct FPackageCaptureError
	{
		EPackageCaptureReason Reason = EPackageCaptureReason::None;
		std::string ObjectPath;
		std::string SchemaName;
		std::string FieldName;
		std::string ArchivePath;
		std::vector<std::string> Route;
		uint64 Actual = 0;
		uint64 Expected = 0;
		std::optional<EArchiveFailureCode> ArchiveCode;
		std::string Message;
		std::variant<std::monostate, FObjectPathError, FPropertyValueError,
			FPropertySnapshotError, FObjectValidationError, FReflectedMapKeyError,
			FDefaultObjectGraphDiagnostic, FPropertyIdentityDiagnostic> Cause;
	};
	COREDOBJECT_API auto ToString(const FPackageCaptureError& Error) -> std::string;
	COREDOBJECT_API auto ToError(const FPackageCaptureError& Error) -> UnifiedError::FError;
	// Physical top-level export -> logical outermost object (e.g. an external
	// actor's world). Bindings are save-scoped, non-owning and never serialized.
	using FExternalPackageRoots = std::unordered_map<FObjectKey, FObjectKey, FObjectKeyHash>;
	// Delta compares with paired defaults. Complete emits all selected values.
	enum class EPackageSaveMode : uint8 { Delta, Complete };

	struct FPackageCaptureOptions
	{
		bool bCooking = false;
		bool bRetainEditorOnlyData = false;
		FArchiveTarget Target;
		const ITargetPlatform* TargetPlatform = nullptr;
		std::shared_ptr<const FObjectSaveOverrides> SaveOverrides;
		std::function<bool(const DObject*, const FProperty*)> PropertyFilter;
		std::function<bool(const DObject*)> ObjectFilter;
		// Called synchronously after PreSave selection and before export serialization.
		std::function<std::expected<void, FPackageCaptureError>(std::span<DObject* const>)> PrepareExports;
		std::function<std::expected<FSoftObjectPath, FPackageCaptureError>(DObject*)> ResolveRedirect;
		std::shared_ptr<const FExternalPackageRoots> ExternalPackageRoots;
	};
	// Non-owning identity of an authored image. The captured index transfers to
	// the package on publication, independently of the linker's export order.
	class FPackageExportSnapshot
	{
	public:
		uint64 ModificationRevision = 0;
		FPackageExportSnapshot() = default;
		FPackageExportSnapshot(FPackageExportSnapshot&&) = default;
		auto operator=(FPackageExportSnapshot&&) -> FPackageExportSnapshot& = default;
		COREDOBJECT_API explicit FPackageExportSnapshot(std::span<DObject* const> Objects);

	private:
		friend class DPackage;
		std::vector<FObjectKey> Keys;
		uint64 Revision = 0;
		uint64 ReachabilityEpoch = 0;
	};

	COREDOBJECT_API auto CapturePackage(DPackage* Package, ObjectPackage::FLinkerTables& OutLinker,
		EPackageSaveMode Mode = EPackageSaveMode::Delta, const FPackageCaptureOptions& Policy = {},
		FPackageExportSnapshot* OutExports = nullptr) -> std::expected<void, FPackageCaptureError>;

	// Prepare once, harvest the live graph, then serialize against the frozen tables.
	COREDOBJECT_API auto SavePackageToMemory(DPackage* Package, FByteBuffer& Bytes, FByteBuffer& External,
		EPackageSaveMode Mode, const FPackageCaptureOptions& Policy,
		ObjectPackage::FPackageMetadata* Registry = nullptr, FPackageExportSnapshot* Exports = nullptr)
		-> ObjectPackage::FPackageWriterResult;
}
