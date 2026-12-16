#include "AssetPackageInspectionInternal.h"
#include "AssetRuntimeStateInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/PackageLinker.h"
#include "AssetPackageFingerprintInternal.h"
#include "Asset/PackageResource.h"
#include "Asset/References.h"
#include "Asset/PackageInventory.h"
#include "Serialization/SharedByteBuffer.h"
#include "DObject/PackageValueCodec.h"
#include "DObject/PackagePersistence.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageWriter.h"
#include "Misc/MountPaths.h"

namespace Durin
{
	using AssetPrivate::LoadPackageBulkBytes;
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
		auto ClassifyPackageIdentity(std::string_view PhysicalPath,
			FPackagePath& OutPath) -> bool
		{
			std::filesystem::path Path(PhysicalPath);
			Path.replace_extension();
			const auto Classified = FMountPaths::ClassifyAssetPath(Path);
			return Classified && FPackagePath::TryCreate(
				Classified->NormalizedVirtualPath, OutPath);
		}
	}

	namespace AssetPrivate
	{
		auto LoadPackageBulkBytes(std::string_view PhysicalPath,
			FByteBuffer& OutBytes) -> std::expected<void, Durin::UnifiedError::FError>
		{
			OutBytes.clear();
			std::filesystem::path BulkPath(PhysicalPath);
			BulkPath.replace_extension(".dbulk");
			std::error_code ErrorCode;
			if (!std::filesystem::is_regular_file(BulkPath, ErrorCode))
			{
				if (ErrorCode && ErrorCode != std::errc::no_such_file_or_directory)
					return Error(Durin::PackageReadErrors::IoError, "Failed to inspect the package bulk companion.");
				return {};
			}
			auto Loaded = FFileHelper::LoadFileToArray(BulkPath, {.MaximumBytes = ObjectPackage::DastMaximumBulkBytes});
			if (!Loaded) return Error(Durin::PackageReadErrors::IoError, Loaded.error().GetMessage());
			OutBytes = std::move(*Loaded);
			return {};
		}
	}

	auto ValidateAssetPackageBytes(FByteView Bytes,
		const FPackagePath& PackagePath, FByteView BulkBytes)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		return AssetPrivate::TaggedPackage::ReadLinker({Bytes, BulkBytes, PackagePath}, Linker);
	}


	auto FAssetPackageField::TryReadString(std::string& OutValue) const -> bool
	{
		Durin::PackagePrivate::FByteReader Reader{Payload};
		return Reader.ReadString(OutValue, Durin::PackagePrivate::MaximumPackageStringBytes) && Reader.Offset == Payload.size();
	}

	namespace
	{
		auto ReadInspectedObjectReference(
			Durin::PackagePrivate::FByteReader& Reader,
			FAssetPackageObjectReference& OutValue) -> bool
		{
			OutValue = {};
			uint8 Kind = 0;
			if (!Reader.Read(Kind) || Kind > 2) return false;
			OutValue.Kind = static_cast<EAssetPackageObjectReferenceKind>(Kind);
			if (OutValue.Kind == EAssetPackageObjectReferenceKind::Null) return true;
			if (OutValue.Kind == EAssetPackageObjectReferenceKind::Internal)
				return Reader.Read(OutValue.ObjectId) && OutValue.ObjectId != 0;
			std::string PathString;
			return Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes)
				&& FSoftObjectPath::TryCreate(PathString, OutValue.ExternalPath);
		}
	}

	auto FAssetPackageField::TryReadObjectReference(
		FAssetPackageObjectReference& OutValue) const -> bool
	{
		Durin::PackagePrivate::FByteReader Reader{Payload};
		return ReadInspectedObjectReference(Reader, OutValue)
			&& Reader.Offset == Payload.size();
	}

	auto FAssetPackageField::TryReadObjectReferenceArray(
		std::vector<FAssetPackageObjectReference>& OutValues) const -> bool
	{
		OutValues.clear();
		Durin::PackagePrivate::FByteReader Reader{Payload};
		uint64 Count = 0;
		if (!Reader.Read(Count) || Count > 10000000) return false;
		OutValues.reserve(static_cast<size_t>(Count));
		for (uint64 Index = 0; Index < Count; ++Index)
		{
			FAssetPackageObjectReference Value;
			if (!ReadInspectedObjectReference(Reader, Value)) return false;
			OutValues.push_back(std::move(Value));
		}
		return Reader.Offset == Payload.size();
	}

	auto FAssetPackageField::TryReadBulkDataStorageDescriptor(
		FPackageBulkStorageDescriptor& OutValue, bool bValidateInlinePayload) const -> bool
	{
		OutValue = {};
		if (Kind != DurinCodeGen::EPropertyGenFlags::BulkData
			|| SourceFormatVersion != ObjectPackage::DastFormatVersion) return false;
		Durin::PackagePrivate::FByteReader Reader{Payload};
		uint32 Version = 0;
		uint8 Placement = 0;
		uint8 Reserved = 0;
		uint16 Alignment = 0;
		uint32 ElementSize = 0;
		uint64 FieldIndex = 0;
		uint64 HashLow = 0;
		uint64 HashHigh = 0;
		if (!Reader.Read(Version) || Version != 1
			|| !Reader.Read(Placement) || Placement > 1
			|| !Reader.Read(Reserved) || Reserved != 0
			|| !Reader.Read(Alignment) || Alignment == 0 || Alignment > 4096
			|| (Alignment & (Alignment - 1)) != 0
			|| !Reader.Read(ElementSize) || ElementSize == 0
			|| !Reader.Read(FieldIndex) || FieldIndex == 0
			|| !Reader.Read(OutValue.PayloadId)
			|| !Reader.Read(HashLow) || !Reader.Read(HashHigh)
			|| !Reader.Read(OutValue.LogicalByteCount)
			|| !Reader.Read(OutValue.StoredByteCount)
			|| !Reader.Read(OutValue.SegmentOffset)) return false;
		OutValue.ContentHash = {HashLow, HashHigh};
		OutValue.StorageKind = Placement == 0
			? EPackageBulkStorageKind::Inline
			: EPackageBulkStorageKind::External;
		OutValue.Alignment = Alignment;
		if (!OutValue.PayloadId.IsValid() || OutValue.ContentHash.IsZero()
			|| OutValue.LogicalByteCount != OutValue.StoredByteCount) return false;
		if (Placement == 1)
			return OutValue.SegmentOffset % Alignment == 0
				&& Reader.Offset == Payload.size();
		if (Alignment != 1 || OutValue.SegmentOffset != 0
			|| Reader.Offset > Payload.size()
			|| OutValue.StoredByteCount != Payload.size() - Reader.Offset) return false;
		return !bValidateInlinePayload || FXxHash128::HashBuffer(
			FByteView(Payload).subspan(Reader.Offset))
			== OutValue.ContentHash;
	}

	auto FAssetPackageField::TryReadEditorBulkDataStorageDescriptor(
		FPackageBulkStorageDescriptor& OutValue) const -> bool
	{
		return TryReadBulkDataStorageDescriptor(OutValue);
	}

	namespace
	{
		auto ReadInspectedStructFields(Durin::PackagePrivate::FByteReader& Reader, uint32 SourceFormatVersion,
			std::vector<FAssetPackageField>& OutFields) -> bool
		{
			std::string StructName;
			uint64 FieldCount = 0;
			if (!Reader.ReadString(StructName, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| !Reader.Read(FieldCount) || FieldCount > 100000) return false;
			OutFields.reserve(static_cast<size_t>(FieldCount));
			for (uint64 Index = 0; Index < FieldCount; ++Index)
			{
				FAssetPackageField Field;
				uint8 FieldKind = 0;
				uint64 PayloadSize = 0;
				if (!Reader.ReadString(Field.DeclaringClass, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.ReadString(Field.Name, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.Read(FieldKind)
					|| !Reader.ReadString(Field.TypeSignature, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.Read(PayloadSize)
					|| Reader.Offset > Reader.Bytes.size()
					|| PayloadSize > Reader.Bytes.size() - Reader.Offset) return false;
				Field.Kind = static_cast<DurinCodeGen::EPropertyGenFlags>(FieldKind);
				Field.SourceFormatVersion = SourceFormatVersion;
				Field.Payload.resize(static_cast<size_t>(PayloadSize));
				if (PayloadSize != 0
					&& !Reader.ReadBytes(Field.Payload.data(), static_cast<size_t>(PayloadSize)))
					return false;
				OutFields.push_back(std::move(Field));
			}
			return true;
		}
	}

	auto FAssetPackageField::TryInspectStructFields(
		std::vector<FAssetPackageField>& OutFields) const -> bool
	{
		OutFields.clear();
		if (Kind != DurinCodeGen::EPropertyGenFlags::Struct) return false;
		Durin::PackagePrivate::FByteReader Reader{Payload};
		return ReadInspectedStructFields(Reader, SourceFormatVersion, OutFields)
			&& Reader.Offset == Payload.size();
	}

	auto FAssetPackageField::TryInspectStructArray(
		std::vector<std::vector<FAssetPackageField>>& OutElements) const -> bool
	{
		OutElements.clear();
		if (Kind != DurinCodeGen::EPropertyGenFlags::Array
			|| !TypeSignature.starts_with("Array<Struct<")) return false;
		Durin::PackagePrivate::FByteReader Reader{Payload};
		uint64 Count = 0;
		if (!Reader.Read(Count) || Count > 100000 || Count > Payload.size() / 16) return false;
		std::vector<std::vector<FAssetPackageField>> Elements(static_cast<size_t>(Count));
		for (auto& Fields : Elements)
			if (!ReadInspectedStructFields(Reader, SourceFormatVersion, Fields)) return false;
		if (Reader.Offset != Payload.size()) return false;
		OutElements = std::move(Elements);
		return true;
	}

	namespace
	{
		auto ReadPackageTables(std::string_view PhysicalPath, const FPackagePath& PackagePath,
			ObjectPackage::FLinkerTables& Linker, FSharedByteBuffer* OutSegment = nullptr)
			-> std::expected<FAssetPackageFingerprint, UnifiedError::FError>
		{
			const std::filesystem::path File(PhysicalPath);
			auto ReadAccess = FPackageFileAccess::TryReadPackage(File);
			if (!ReadAccess)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Package output is being written."});
			auto Bytes = FFileHelper::LoadFileToArray(PhysicalPath, {.MaximumBytes = ObjectPackage::DastMaximumPackageBytes});
			if (!Bytes)
				return std::unexpected(UnifiedError::FError{PackageReadErrors::IoError, Bytes.error().GetMessage()});
			auto Timestamp = AssetPrivate::ReadPackageTimestamp(File);
			if (!Timestamp) return std::unexpected(Timestamp.error());
			const auto MainDigest = FXxHash128::HashBuffer(*Bytes);
			if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(PackagePath, MainDigest); !Valid)
				return std::unexpected(std::move(Valid.error()));
			FByteBuffer BulkBytes;
			if (auto Result = LoadPackageBulkBytes(PhysicalPath, BulkBytes); !Result)
				return std::unexpected(std::move(Result.error()));
			if (auto Result = AssetPrivate::TaggedPackage::ReadLinker({*Bytes, BulkBytes, PackagePath}, Linker); !Result)
				return std::unexpected(std::move(Result.error()));
			if (OutSegment) *OutSegment = FSharedByteBuffer::Take(std::move(BulkBytes));
			return FAssetPackageFingerprint{.FileSize = Bytes->size(), .LastWriteTimeTicks = *Timestamp,
				.ContentHash = MainDigest, .ReaderVersion = ObjectPackage::DastFormatVersion};
		}
	}

	auto ReadValidatedAssetPackageHeader(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		std::vector<FPackageBulkStoragePayload>* OutStorage) -> std::expected<FAssetPackageHeader, UnifiedError::FError>
	{
		if (OutStorage) OutStorage->clear();
		ObjectPackage::FLinkerTables Linker;
		FSharedByteBuffer Segment;
		if (auto Read = ReadPackageTables(PhysicalPath, PackagePath, Linker, OutStorage ? &Segment : nullptr); !Read)
			return std::unexpected(std::move(Read.error()));
		if (OutStorage)
		{
			for (const auto& Entry : AssetPrivate::TaggedPackage::CollectBulkEntries(Linker))
			{
				const bool External = Entry.Placement == EPackageBulkDataPlacement::External;
				OutStorage->push_back({.Descriptor = {
					.PayloadId = AssetPrivate::TaggedPackage::BulkPayloadId(Entry.ContentId),
					.LogicalByteCount = Entry.LogicalSize, .StoredByteCount = Entry.StoredSize,
					.ContentHash = Entry.ContentId,
					.StorageKind = External ? EPackageBulkStorageKind::External : EPackageBulkStorageKind::Inline,
					.SegmentOffset = Entry.SegmentOffset, .Alignment = Entry.Alignment},
					.Buffer = External ? Segment.MakeView(Entry.SegmentOffset, Entry.StoredSize) : FSharedByteBuffer{}});
			}
		}
		return FAssetPackageHeader::FromMetadata(std::move(Linker.Metadata));
	}

	auto ReadAssetPackageInventory(std::string_view PhysicalPath, const FPackagePath& PackagePath, bool bIncludeInternal)
		-> std::expected<FAssetPackageInventory, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return std::unexpected(std::move(Fingerprint.error()));
		FAssetPackageInventory Result;
		if (auto Read = AssetPrivate::TaggedPackage::ExtractReferences(Linker, *Fingerprint, *Result.References, bIncludeInternal); !Read)
			Result.References = std::unexpected(std::move(Read.error()));
		Result.Exports.reserve(Linker.Exports.size());
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			const auto& Export = Linker.Exports[Index];
			ObjectPackage::FPackageIndex Id;
			std::string Path;
			if (!ObjectPackage::FPackageIndex::TryExport(Index, Id) || !Linker.TryResolvePath(Id, Path))
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid export path."});
			Result.Exports.push_back({Export.Outer.IsExport() ? Export.Outer.GetTableIndex() + 1 : 0,
				Export.ObjectName, Export.ClassName, std::move(Path)});
		}
		Result.Header = FAssetPackageHeader::FromMetadata(std::move(Linker.Metadata));
		return Result;
	}

	auto ReadAssetPackageReferences(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		std::vector<FAssetReferenceEdge>& OutReferences) -> std::expected<FAssetPackageFingerprint, UnifiedError::FError>
	{
		OutReferences.clear();
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return Fingerprint;
		if (auto Result = AssetPrivate::TaggedPackage::ExtractReferences(Linker, *Fingerprint, OutReferences); !Result)
			return std::unexpected(std::move(Result.error()));
		return Fingerprint;
	}

	auto InspectAssetPackage(std::string_view PhysicalPath, FAssetPackageInspection& OutInspection) -> std::expected<void, Durin::UnifiedError::FError>
	{
		FPackagePath PackagePath;
		if (!ClassifyPackageIdentity(PhysicalPath, PackagePath))
			return Error(Durin::AssetLoadErrors::InvalidPath, "DAST inspection requires a mounted package identity.");
		return InspectAssetPackage(PhysicalPath, PackagePath, OutInspection);
	}

	auto InspectAssetPackage(std::string_view PhysicalPath,
		const FPackagePath& PackagePath,
		FAssetPackageInspection& OutInspection) -> std::expected<void, Durin::UnifiedError::FError>
	{
		OutInspection = {};
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return std::unexpected(std::move(Fingerprint.error()));
		if (auto Result = AssetPrivate::TaggedPackage::Inspect(std::move(Linker), Fingerprint->ContentHash, OutInspection); !Result)
			return Result;
		OutInspection.PhysicalPath = PhysicalPath;
		OutInspection.Fingerprint = *Fingerprint;
		return {};
	}
}
