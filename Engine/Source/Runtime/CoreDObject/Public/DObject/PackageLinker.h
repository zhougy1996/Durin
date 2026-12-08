#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetBundleData.h"
#include "DObject/ObjectThumbnail.h"

#include "CoreDObjectAPI.h"
#include "DObject/AssetPath.h"
#include "DObject/ObjectMacros.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/Archive.h"

namespace Durin::ObjectPackage
{
	// Identifies a null, import-table, or export-table entry without exposing wire arithmetic.
	class FPackageIndex
	{
	public:
		enum class EKind : uint8
		{
			Null,
			Import,
			Export,
		};

		static auto Null() -> FPackageIndex { return {}; }
		COREDOBJECT_API static auto TryFromRaw(int64 Raw, FPackageIndex& Out) -> bool;
		COREDOBJECT_API static auto TryImport(uint64 ZeroBasedIndex, FPackageIndex& Out) -> bool;
		COREDOBJECT_API static auto TryExport(uint64 ZeroBasedIndex, FPackageIndex& Out) -> bool;

		auto GetKind() const -> EKind { return Kind; }
		auto IsNull() const -> bool { return Kind == EKind::Null; }
		auto IsImport() const -> bool { return Kind == EKind::Import; }
		auto IsExport() const -> bool { return Kind == EKind::Export; }
		auto GetTableIndex() const -> uint32 { return TableIndex; }
		COREDOBJECT_API auto ToRaw() const -> int64;

		auto operator<=>(const FPackageIndex&) const = default;

	private:
		EKind Kind = EKind::Null;
		uint32 TableIndex = 0;
	};

	// Format-neutral recursive identity of one serialized reflected value.
	enum class EValueKind : uint8
	{
		Bool,
		I8,
		I16,
		I32,
		I64,
		U8,
		U16,
		U32,
		U64,
		F32,
		F64,
		String,
		Name,
		Guid,
		Enum,
		Intrinsic,
		Struct,
		FixedArray,
		Array,
		Map,
		HardReference,
		SoftReference,
		Byte,
		Bytes,
		BulkData,
	};

	struct FSerializedType
	{
		EValueKind Kind = EValueKind::Bool;
		std::string QualifiedName;
		uint64 Parameter = 0;
		std::vector<FSerializedType> Children;

		COREDOBJECT_API auto operator==(const FSerializedType& Other) const -> bool;
		COREDOBJECT_API auto operator<=>(const FSerializedType& Other) const -> std::strong_ordering;
	};

	struct FSerializedField
	{
		std::string Name;
		FSerializedType Type;
		uint64 AuthoredFlags = 0;

		auto operator==(const FSerializedField&) const -> bool = default;
	};

	struct FSerializedSchema
	{
		std::string QualifiedName;
		std::vector<FSerializedField> Fields;

		auto operator==(const FSerializedSchema&) const -> bool = default;
	};

	enum class EPropertyProvenance : uint8
	{
		Implicit,
		Explicit,
		Forced,
	};

	// Detached logical value used by construct-free linkers and migration adapters.
	enum class EBulkStorageKind : uint8
	{
		Unset,
		Inline,
		External,
	};

	struct FSerializedValue
	{
		bool Bool = false;
		int64 Signed = 0;
		uint64 Unsigned = 0;
		uint64 FloatingBits = 0;
		std::string Text;
		uint32 NameNumber = 0;
		FGuid Guid;
		FByteBuffer Bytes;
		std::vector<uint64> ComponentBits;
		std::vector<FSerializedValue> Elements;
		// Sparse Struct fields carry explicit types; complete values may reuse the shared descriptor.
		std::optional<std::vector<FSerializedType>> FieldTypes;
		EArchiveStructBaseline Baseline = EArchiveStructBaseline::Complete;
		std::vector<std::string> FieldNames;
		std::vector<EPropertyProvenance> Provenances;
		FPackageIndex Reference;
		uint32 BulkElementSize = 0;
		uint32 BulkAlignment = 0;
		uint64 BulkOffset = 0;
		uint64 BulkStoredSize = 0;
		FXxHash128 BulkContentHash;
		EBulkStorageKind BulkStorage = EBulkStorageKind::Unset;
		bool bBulkPayloadAvailable = true;

		auto operator==(const FSerializedValue&) const -> bool = default;
	};

	inline auto StructFieldTypes(const FSerializedType& Type, const FSerializedValue& Value)
		-> const std::vector<FSerializedType>&
	{
		return Value.FieldTypes ? *Value.FieldTypes : Type.Children;
	}

	// Owns one tagged property and all detached data required to interpret it.
	struct FPropertyTag
	{
		std::string DeclaringType;
		std::string FieldName;
		FSerializedType Type;
		EPropertyProvenance Provenance = EPropertyProvenance::Implicit;
		FSerializedValue Value;
		FByteBuffer Payload;

		auto operator==(const FPropertyTag&) const -> bool = default;
	};

	struct FPackageImport
	{
		// Exact cross-package top-level or subobject target.
		FSoftObjectPath ObjectPath;
		std::string ClassName;
		FPackageIndex Outer;

		auto operator==(const FPackageImport&) const -> bool = default;
	};

	inline constexpr EObjectFlags PackageLoadFlags = EObjectFlags::Public | EObjectFlags::Standalone
		| EObjectFlags::Transactional | EObjectFlags::ClassDefaultObject | EObjectFlags::DefaultSubobject;

	struct FPackageExport
	{
		std::string ObjectName;
		std::string ClassName;
		FPackageIndex Outer;
		std::vector<FPropertyTag> Properties;
		bool bUseClassDefaults = false;
		EObjectFlags ObjectFlags = EObjectFlags::NoFlags;

		auto operator==(const FPackageExport&) const -> bool = default;
	};

	using FCustomVersion = Durin::FCustomVersion;

	struct FPackageSummary
	{
		FPackagePath PackagePath;
		struct FTopLevelAsset
		{
			FPackageIndex Export;
			FTopLevelAssetPath AssetPath;
			std::string ClassName;
			FSoftObjectPath RedirectDestination;
			FPrimaryAssetId PrimaryAssetId;
			FAssetBundleData AssetBundleData;

			auto operator==(const FTopLevelAsset&) const -> bool = default;
		};
		std::vector<FTopLevelAsset> TopLevelAssets;
		std::vector<FPackagePath> HardPackageDependencies;
		std::vector<FPackagePath> SoftPackageDependencies;
		std::vector<FPackagePath> BuildPackageDependencies;
		std::vector<std::string> SearchableNames;

		auto operator==(const FPackageSummary&) const -> bool = default;
	};

	enum class ELinkerError : uint8
	{
		None, OuterCycle, ImportIndexOutOfRange, ExportIndexOutOfRange,
	};

	struct FLinkerError
	{
		ELinkerError Code = ELinkerError::None;
		FPackageIndex RequestedIndex;
		FPackageIndex FailedIndex;
		size_t TableSize = 0;
		auto HasError() const -> bool { return Code != ELinkerError::None; }
	};


	COREDOBJECT_API auto ToString(const FLinkerError& Error) -> std::string;

	// Owns the format-neutral package tables consumed by save/load linkers.
	class FLinkerTables
	{
	public:
		uint32 FormatVersion = 12;
		FPackageSummary Summary;
#if DURIN_WITH_EDITORONLY_DATA
		FThumbnailMap Thumbnails;
#endif
		std::vector<std::string> Names;
		std::vector<FSerializedType> Types;
		std::vector<FSerializedSchema> Schemas;
		std::vector<FCustomVersion> CustomVersions;
		std::vector<FPackageImport> Imports;
		std::vector<FPackageExport> Exports;

		COREDOBJECT_API auto TryGetName(uint64 OneBasedIndex, std::string_view& Out) const -> bool;
		COREDOBJECT_API auto TryGetType(uint64 OneBasedIndex, const FSerializedType*& Out) const -> bool;
		COREDOBJECT_API auto TryGetSchema(uint64 OneBasedIndex, const FSerializedSchema*& Out) const -> bool;
		COREDOBJECT_API auto TryGetImport(FPackageIndex Index, const FPackageImport*& Out) const -> bool;
		COREDOBJECT_API auto TryGetExport(FPackageIndex Index, const FPackageExport*& Out) const -> bool;
		COREDOBJECT_API auto TryResolvePath(FPackageIndex Index, std::string& Out) const -> std::expected<void, FLinkerError>;

		auto operator==(const FLinkerTables&) const -> bool = default;
	};
}
