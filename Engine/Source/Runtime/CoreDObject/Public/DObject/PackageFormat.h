#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "DObject/AssetBundleData.h"

#include "CoreDObjectAPI.h"
#include "DObject/CanonicalMapKey.h"
#include "DObject/PackageFileSummary.h"

namespace Durin::ObjectPackage
{
	inline constexpr uint32 DastPackageMagic = 0x54534144;
	inline constexpr uint32 DastFormatVersion = FPackageFileSummary::Version;
	inline constexpr uint64 DastMaximumHeaderBytes = 16ull * 1024ull * 1024ull;
	inline constexpr uint64 DastMaximumPackageBytes = 1024ull * 1024ull * 1024ull;
	inline constexpr uint64 DastMaximumBulkBytes = 1024ull * 1024ull * 1024ull;
	inline constexpr uint64 DastMaximumTableEntries = 1'048'575;
	inline constexpr uint64 DastMaximumStringBytes = 1024ull * 1024ull;
	inline constexpr uint64 DastMaximumContainerElements = 1'048'575;
	inline constexpr uint32 DastMaximumValueDepth = 64;

	enum class EPackageWriterFailure : uint8
	{
		None,
		InvalidInput,
		InvalidUtf8,
		InvalidIndex,
		InvalidTopology,
		InvalidType,
		InvalidValue,
		DuplicateIdentity,
		InvalidBulkData,
		LimitExceeded,
		ArithmeticOverflow,
		AliasedOutput,
	};

	enum class EPackageWriterReason : uint8
	{
		None,
		RequiredNameEmpty,
		NameLimit,
		InvalidNameUtf8,
		MissingType,
		UnresolvedTablePath,
		ImportIndex,
		ExportIndex,
		InvalidStructBaseline,
		ValueDepth,
		SignedRange,
		UnsignedRange,
		Float32Width,
		EnumRange,
		InvalidString,
		IntrinsicComponentCount,
		StructDescriptor,
		DuplicateStructField,
		FixedArrayCount,
		ArrayLimit,
		MapCount,
		DuplicateMapKey,
		BlobLimit,
		InvalidBulkDescriptor,
		InvalidSoftPath,
		UnsupportedVersion,
		TableLimit,
		InvalidTopLevelAsset,
		TopLevelExportMismatch,
		DuplicateImport,
		DuplicateExport,
		DuplicateTopLevelAsset,
		MissingTopLevelAsset,
		CustomVersionLimit,
		InvalidCustomVersion,
		DuplicateCustomVersion,
		DuplicateProperty,
		InvalidProvenance,
		NameTableLimit,
		ByteRange,
		ValueSectionLimit,
		BulkAlignmentOverflow,
		BulkPaddingLimit,
		BulkSegmentLimit,
		MissingBulkPayload,
		RecordLimit,
		SectionLimit,
		PackageLimit,
		HeaderLimit,
		AliasedOutput,
		CanonicalKeyRejected,
		IncompleteEncoding,
		ContainerShape,
	};

	struct FPackageWriterResult
	{
		EPackageWriterFailure Failure = EPackageWriterFailure::None;
		std::string LogicalPath;
		EPackageWriterReason Reason = EPackageWriterReason::None;
		std::string Message;
		std::string Subject;
		std::optional<UnifiedError::FError> Cause;

		auto Succeeded() const -> bool { return Failure == EPackageWriterFailure::None; }
		explicit operator bool() const { return Succeeded(); }
		auto Reset() -> void { *this = {}; }
	};
	COREDOBJECT_API auto FormatPackageError(const FPackageWriterResult& Error) -> std::string;
	// Convert a failed encoding result while preserving an existing lower-layer cause.
	COREDOBJECT_API auto ToError(const FPackageWriterResult& Error) -> UnifiedError::FError;

	enum class EPackageReaderFailure : uint8
	{
		None,
		InvalidFormatHeader,
		InvalidDirectory,
		HashMismatch,
		InvalidRegistry,
		InvalidTable,
		InvalidIndex,
		InvalidTopology,
		InvalidValue,
		InvalidBulkData,
		NonCanonical,
		LimitExceeded,
		ArithmeticOverflow,
	};

	enum class EPackageReaderReason : uint8
	{
		None,
		InputExtent,
		DeclaredExtent,
		UnsupportedVersion,
		FormatHeader,
		Directory,
		DigestMismatch,
		NameTableHeader,
		NonCanonicalNames,
		NameTableTrailing,
		ImportTableHeader,
		ImportRecord,
		ImportPath,
		ImportTableTrailing,
		MissingPackageIdentity,
		RegistryIdentity,
		TopLevelRecord,
		TopLevelPath,
		TopLevelOrder,
		RedirectPath,
		RegistryListCount,
		RegistryListOrder,
		DependencyPath,
		RegistryBulk,
		ExportTableHeader,
		ExportRecord,
		ExportTableTrailing,
		CustomVersionRecord,
		ValueDepth,
		StructBaseline,
		ExportBaseline,
		PropertyValue,
		ValueTrailing,
		BulkDescriptor,
		BulkRange,
		BulkHash,
		BulkLimit,
		MalformedTable,
		TopLevelTopology,
		MissingTopLevelAsset,
		ExternalBulkHash,
		ExportTopology,
		BulkCoverage,
		ValueShape,
		NonCanonicalBytes,
	};

	struct FPackageReaderResult
	{
		EPackageReaderFailure Failure = EPackageReaderFailure::None;
		std::string LogicalPath;
		EPackageReaderReason Reason = EPackageReaderReason::None;
		std::string Message;
		std::string Subject;

		auto Succeeded() const -> bool { return Failure == EPackageReaderFailure::None; }
		explicit operator bool() const { return Succeeded(); }
		auto Reset() -> void { *this = {}; }
	};
	COREDOBJECT_API auto FormatPackageError(const FPackageReaderResult& Error) -> std::string;

	// On success, optional metadata contains the Registry records emitted during encoding.
	COREDOBJECT_API auto WritePackage(
		const FLinkerTables& Linker,
		FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageMetadata* OutRegistry = nullptr) -> FPackageWriterResult;

#if DURIN_WITH_EDITORONLY_DATA
	// Reads only front matter, the thumbnail directory, and named images. Absent names are omitted.
	COREDOBJECT_API auto LoadThumbnailsFromPackage(const std::filesystem::path& Filename,
		std::span<const std::string> ObjectNames, FThumbnailMap& Out,
		uint64 MaximumThumbnailBytes = DastMaximumPackageBytes) -> FPackageReaderResult;
#endif

	// Validates exactly the declared front matter and publishes package-level Registry data.
	COREDOBJECT_API auto ReadPackageRegistry(
		FByteView FrontMatter,
		uint64 PhysicalPackageBytes,
		uint64 PhysicalBulkBytes,
		const FPackagePath& PackagePath,
		FPackageMetadata& OutRegistry) -> FPackageReaderResult;
	// Both policies validate external payloads, padding and the segment digest.
	// ValidateOnly retains descriptors without copying external bytes into the linker.
	enum class EExternalBulkPolicy : uint8 { Load, ValidateOnly };

	COREDOBJECT_API auto ReadPackage(
		FByteView PackageBytes,
		FByteView BulkBytes,
		const FPackagePath& PackagePath,
		FLinkerTables& OutLinker,
		EExternalBulkPolicy Policy = EExternalBulkPolicy::Load) -> FPackageReaderResult;
	COREDOBJECT_API auto ReadPackageMetadata(
		FByteView PackageBytes,
		uint64 PhysicalBulkBytes,
		const FPackagePath& PackagePath,
		FLinkerTables& OutLinker) -> FPackageReaderResult;
}
