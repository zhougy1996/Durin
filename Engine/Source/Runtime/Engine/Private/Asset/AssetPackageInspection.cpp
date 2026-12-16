#include "Asset/PackageInspection.h"
#include "AssetPackageInspectionInternal.h"
#include "AssetRuntimeStateInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/PackageLinker.h"
#include "AssetPackageFingerprintInternal.h"
#include "Asset/References.h"
#include "Asset/PackageInventory.h"
#include "Serialization/SharedByteBuffer.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageWriter.h"

namespace Durin
{
	using AssetPrivate::LoadPackageBulkBytes;
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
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
}
