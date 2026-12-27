#include "DObject/PackageFormat.h"

namespace Durin::ObjectPackage
{
	auto ToError(const FPackageWriterResult& Error) -> UnifiedError::FError
	{
		auto Cause = Error.Cause ? *Error.Cause : UnifiedError::FError{
			{"PackageEncoding", Error.Reason == EPackageWriterReason::UnsupportedVersion ? "UnsupportedVersion" : "InvalidData"},
			FormatPackageError(Error)};
		if (!Error.LogicalPath.empty()) Cause.PushContext("encoding path", Error.LogicalPath);
		return Cause;
	}

	auto FormatPackageError(const FPackageWriterResult& Error) -> std::string
	{
		if (Error.Cause) return Error.LogicalPath.empty() ? Error.Cause->ToString()
			: std::format("{} at '{}'", Error.Cause->ToString(), Error.LogicalPath);
		if (!Error.Message.empty()) return Error.LogicalPath.empty() ? Error.Message
			: std::format("{} at '{}'", Error.Message, Error.LogicalPath);
		switch (Error.Reason)
		{
		case EPackageWriterReason::IncompleteEncoding: return "Package encoding did not complete.";
		case EPackageWriterReason::None: return {};
		case EPackageWriterReason::RequiredNameEmpty: return "A required package name is empty.";
		case EPackageWriterReason::NameLimit: return "A package name exceeds the format string limit.";
		case EPackageWriterReason::InvalidNameUtf8: return "A package name is not valid UTF-8.";
		case EPackageWriterReason::MissingType: return "A serialized property type is missing.";
		case EPackageWriterReason::UnresolvedTablePath: return "A package table path cannot be resolved.";
		case EPackageWriterReason::ImportIndex: return "An import index is out of range.";
		case EPackageWriterReason::ExportIndex: return "An export index is out of range.";
		case EPackageWriterReason::InvalidStructBaseline: return "A Struct value requests an invalid or unavailable baseline.";
		case EPackageWriterReason::ValueDepth: return "A serialized value exceeds the format nesting limit.";
		case EPackageWriterReason::SignedRange: return "A signed value is out of range for its type.";
		case EPackageWriterReason::UnsignedRange: return "An unsigned value is out of range for its type.";
		case EPackageWriterReason::Float32Width: return "An F32 value contains bits outside its storage width.";
		case EPackageWriterReason::EnumRange: return "An enum value is out of range for its storage type.";
		case EPackageWriterReason::InvalidString: return "A serialized string is invalid or exceeds the format limit.";
		case EPackageWriterReason::IntrinsicComponentCount: return "An intrinsic value has the wrong component count.";
		case EPackageWriterReason::ContainerShape: return "Container storage does not match its element types.";
		case EPackageWriterReason::StructDescriptor: return "A struct value does not match its descriptor.";
		case EPackageWriterReason::DuplicateStructField: return "A struct contains duplicate field names.";
		case EPackageWriterReason::FixedArrayCount: return "A fixed-array value has the wrong element count.";
		case EPackageWriterReason::ArrayLimit: return "An array exceeds the format element limit.";
		case EPackageWriterReason::MapCount: return "A Map has an invalid entry count.";
		case EPackageWriterReason::DuplicateMapKey: return "A Map contains colliding canonical keys.";
		case EPackageWriterReason::BlobLimit: return "A byte blob exceeds the format package limit.";
		case EPackageWriterReason::InvalidBulkDescriptor: return "BulkData requires explicit valid storage, element size, alignment, and extent.";
		case EPackageWriterReason::InvalidSoftPath: return "A soft reference is not a canonical complete object path.";
		case EPackageWriterReason::UnsupportedVersion: return "Unsupported writer version.";
		case EPackageWriterReason::TableLimit: return "A package table exceeds the format entry limit.";
		case EPackageWriterReason::InvalidTopLevelAsset: return "A top-level asset record is invalid.";
		case EPackageWriterReason::TopLevelExportMismatch: return "A top-level asset record does not match its package-outer export.";
		case EPackageWriterReason::DuplicateImport: return "Two imports have the same logical identity.";
		case EPackageWriterReason::DuplicateExport: return "Two exports have the same logical identity.";
		case EPackageWriterReason::DuplicateTopLevelAsset: return "A top-level asset record is duplicated.";
		case EPackageWriterReason::MissingTopLevelAsset: return "A package-outer export has no top-level asset record.";
		case EPackageWriterReason::CustomVersionLimit: return "The custom version table exceeds the format entry limit.";
		case EPackageWriterReason::InvalidCustomVersion: return "A custom version requires a valid GUID and nonnegative version.";
		case EPackageWriterReason::DuplicateCustomVersion: return "Two custom versions have the same GUID.";
		case EPackageWriterReason::DuplicateProperty: return "An export contains duplicate property identities.";
		case EPackageWriterReason::InvalidProvenance: return "Invalid property provenance.";
		case EPackageWriterReason::NameTableLimit: return "The canonical name table exceeds the format entry limit.";
		case EPackageWriterReason::ByteRange: return "A byte value is out of range.";
		case EPackageWriterReason::ValueSectionLimit: return "A value section exceeded its writer limit.";
		case EPackageWriterReason::BulkAlignmentOverflow: return "BulkData alignment overflowed.";
		case EPackageWriterReason::BulkPaddingLimit: return "BulkData padding exceeds the format limit.";
		case EPackageWriterReason::BulkSegmentLimit: return "BulkData payloads exceed the format segment limit.";
		case EPackageWriterReason::MissingBulkPayload: return "External BulkData payload bytes are unavailable for full emission.";
		case EPackageWriterReason::RecordLimit: return "A package record exceeds the format limit.";
		case EPackageWriterReason::SectionLimit: return "A package section exceeds the format limit.";
		case EPackageWriterReason::PackageLimit: return "The assembled package exceeds the format file limit.";
		case EPackageWriterReason::HeaderLimit: return "The discovery header exceeds its limit.";
		case EPackageWriterReason::AliasedOutput: return "The main and bulk output buffers must not alias.";
		case EPackageWriterReason::CanonicalKeyRejected:
			return "Canonical Map key validation failed.";
		}
		return {};
	}

	auto FormatPackageError(const FPackageReaderResult& Error) -> std::string
	{
		if (!Error.Message.empty()) return Error.LogicalPath.empty() ? Error.Message
			: std::format("{} at '{}'", Error.Message, Error.LogicalPath);
		switch (Error.Reason)
		{
		case EPackageReaderReason::None: return {};
		case EPackageReaderReason::InputExtent: return "DAST input is truncated or exceeds the package limit.";
		case EPackageReaderReason::DeclaredExtent: return "DAST input does not match its declared header or file extent.";
		case EPackageReaderReason::UnsupportedVersion: return "Unsupported package version.";
		case EPackageReaderReason::FormatHeader: return "DAST format header is invalid.";
		case EPackageReaderReason::Directory: return "DAST thumbnail table is invalid.";
		case EPackageReaderReason::DigestMismatch: return "DAST data does not match the saved digest.";
		case EPackageReaderReason::NameTableHeader: return "DAST name table header is invalid.";
		case EPackageReaderReason::NonCanonicalNames: return "DAST names are invalid, duplicate, or out of canonical order.";
		case EPackageReaderReason::NameTableTrailing: return "DAST name table has trailing or malformed bytes.";
		case EPackageReaderReason::ImportTableHeader: return "DAST import table header is invalid.";
		case EPackageReaderReason::ImportRecord: return "A DAST import record is invalid.";
		case EPackageReaderReason::ImportPath: return "A DAST import target is not an exact object path.";
		case EPackageReaderReason::ImportTableTrailing: return "DAST import table has trailing or malformed bytes.";
		case EPackageReaderReason::MissingPackageIdentity: return "The caller-supplied package identity is absent from the canonical name table.";
		case EPackageReaderReason::RegistryIdentity: return "DAST Registry identity fields are invalid.";
		case EPackageReaderReason::TopLevelRecord: return "A DAST top-level asset record is invalid.";
		case EPackageReaderReason::TopLevelPath: return std::format("DAST top-level asset path '{}' is invalid.", Error.Subject);
		case EPackageReaderReason::TopLevelOrder: return "DAST top-level asset paths are duplicate or out of order.";
		case EPackageReaderReason::RedirectPath: return "A DAST redirect destination is invalid.";
		case EPackageReaderReason::RegistryListCount: return "A DAST Registry list count is invalid.";
		case EPackageReaderReason::RegistryListOrder: return "A DAST Registry id list is duplicate or out of order.";
		case EPackageReaderReason::DependencyPath: return "A DAST dependency is not a canonical package reference.";
		case EPackageReaderReason::RegistryBulk: return "DAST Registry bulk binding or extent is invalid.";
		case EPackageReaderReason::ExportTableHeader: return "DAST export table header is invalid.";
		case EPackageReaderReason::ExportRecord: return "A DAST export record is invalid.";
		case EPackageReaderReason::ExportTableTrailing: return "DAST export table has trailing or malformed bytes.";
		case EPackageReaderReason::CustomVersionRecord: return "A DAST custom-version record is invalid.";
		case EPackageReaderReason::ValueDepth: return "A DAST value exceeds the nesting limit.";
		case EPackageReaderReason::StructBaseline: return "Invalid Struct baseline mode.";
		case EPackageReaderReason::ExportBaseline: return "Invalid export baseline mode.";
		case EPackageReaderReason::PropertyValue: return "A DAST property value is malformed.";
		case EPackageReaderReason::ValueTrailing: return "DAST value section has trailing bytes.";
		case EPackageReaderReason::BulkDescriptor: return "A BulkData descriptor is invalid.";
		case EPackageReaderReason::BulkRange: return "A BulkData range, alignment, or padding is invalid.";
		case EPackageReaderReason::BulkHash: return "A BulkData payload digest does not match.";
		case EPackageReaderReason::BulkLimit: return "The supplied DAST bulk segment exceeds its limit.";
		case EPackageReaderReason::MalformedTable: return "A DAST package table is malformed.";
		case EPackageReaderReason::TopLevelTopology: return "A DAST top-level asset record does not match export topology.";
		case EPackageReaderReason::MissingTopLevelAsset: return "A DAST package-outer export is missing its top-level asset record.";
		case EPackageReaderReason::ExternalBulkHash: return "The external DAST bulk segment binding does not match.";
		case EPackageReaderReason::ExportTopology: return "The DAST export topology is invalid.";
		case EPackageReaderReason::BulkCoverage: return "External BulkData does not cover its segment.";
		case EPackageReaderReason::ValueShape: return "A DAST value violates its declared type, schema or baseline context.";
		case EPackageReaderReason::NonCanonicalBytes: return "DAST bytes violate canonical ordering or value representation.";
		}
		return {};
	}

}
