#include "AssetPackageInspectionInternal.h"
#include "Misc/PackageFilePath.h"
#include "AssetRuntimeStateInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "AssetPackageFingerprintInternal.h"
#include "Asset/References.h"
#include "Asset/PackageInventory.h"
#include "Serialization/SharedByteBuffer.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageWriter.h"

namespace Durin
{
	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }

		auto LoadPackageBulkBytes(std::string_view PhysicalPath,
			FByteBuffer& OutBytes) -> std::expected<void, Durin::UnifiedError::FError>
		{
			OutBytes.clear();
			auto BulkPath = PackageFiles::Bulk(PhysicalPath);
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

	auto AssetPrivate::ReadPackageWithCompanion(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		FByteView Main, ObjectPackage::FLinkerTables& Linker, std::vector<FPackageBulkStoragePayload>* OutStorage)
		-> std::expected<void, UnifiedError::FError>
	{
		FByteBuffer BulkBytes;
		if (auto Read = LoadPackageBulkBytes(PhysicalPath, BulkBytes); !Read) return Read;
		std::vector<FPackageBulkDataEntry> Entries;
		if (auto Read = TaggedPackage::ReadLinker({.PackageBytes = Main, .BulkBytes = BulkBytes,
			.PackagePath = PackagePath, .PhysicalPath = PhysicalPath,
			.OutBulkEntries = OutStorage ? &Entries : nullptr}, Linker,
			ObjectPackage::EExternalBulkPolicy::ValidateOnly); !Read) return Read;
		if (OutStorage)
		{
			const auto Segment = FSharedByteBuffer::Take(std::move(BulkBytes));
			OutStorage->reserve(Entries.size());
			for (const auto& Entry : Entries)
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
		return {};
	}

	auto ValidateAssetPackageBytes(FByteView Bytes,
		const FPackagePath& PackagePath, FByteView BulkBytes)
		-> std::expected<void, Durin::UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		return AssetPrivate::TaggedPackage::ReadLinker({Bytes, BulkBytes, PackagePath}, Linker,
			ObjectPackage::EExternalBulkPolicy::ValidateOnly);
	}

	namespace
	{
		auto ReadPackageTables(std::string_view PhysicalPath, const FPackagePath& PackagePath,
			ObjectPackage::FLinkerTables& Linker, std::vector<FPackageBulkStoragePayload>* OutStorage = nullptr)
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
			if (GetAssetRuntimeConfiguration().IsCooked())
				if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(PackagePath, MainDigest); !Valid)
					return std::unexpected(std::move(Valid.error()));
			if (auto Read = AssetPrivate::ReadPackageWithCompanion(PhysicalPath, PackagePath, *Bytes, Linker, OutStorage); !Read)
				return std::unexpected(std::move(Read.error()));
			return FAssetPackageFingerprint{.FileSize = Bytes->size(), .LastWriteTimeTicks = *Timestamp,
				.ContentHash = MainDigest, .ReaderVersion = ObjectPackage::DastFormatVersion};
		}
	}

	auto ReadValidatedAssetPackageHeader(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		std::vector<FPackageBulkStoragePayload>* OutStorage) -> std::expected<FAssetPackageHeader, UnifiedError::FError>
	{
		if (OutStorage) OutStorage->clear();
		ObjectPackage::FLinkerTables Linker;
		if (auto Read = ReadPackageTables(PhysicalPath, PackagePath, Linker, OutStorage); !Read)
			return std::unexpected(std::move(Read.error()));
		return FAssetPackageHeader::FromMetadata(std::move(Linker.Metadata));
	}

	auto ReadAssetPackageInventory(std::string_view PhysicalPath, const FPackagePath& PackagePath, bool bIncludeInternal)
		-> std::expected<FAssetPackageInventory, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return std::unexpected(std::move(Fingerprint.error()));
		FAssetPackageInventory Result;
		if (auto Read = AssetPrivate::TaggedPackage::ExtractReferences(Linker, *Fingerprint, Result.References, bIncludeInternal); !Read)
			Result.ReferenceError = std::move(Read.error());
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

	auto ReadAssetPackageHardTargets(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		const std::unordered_set<FTopLevelAssetPath>& ExcludedOwners)
		-> std::optional<std::unordered_set<FTopLevelAssetPath>>
	{
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return std::nullopt;
		std::vector<FAssetReferenceEdge> Edges;
		if (!AssetPrivate::TaggedPackage::ExtractReferences(Linker, *Fingerprint, Edges, true)) return std::nullopt;

		std::unordered_set<FTopLevelAssetPath> Targets;
		std::unordered_map<uint64, bool> Excluded;
		for (const auto& Edge : Edges)
		{
			if (Edge.Kind == EAssetReferenceKind::SoftObject) continue;
			auto [It, Added] = Excluded.try_emplace(Edge.SourceObjectId, false);
			if (Added)
			{
				const auto* Export = &Linker.Exports.at(Edge.SourceObjectId - 1);
				while (Export->Outer.IsExport()) Export = &Linker.Exports.at(Export->Outer.GetTableIndex());
				FTopLevelAssetPath Owner;
				if (!FTopLevelAssetPath::TryCreate(PackagePath, Export->ObjectName, Owner))
					return std::nullopt;
				It->second = ExcludedOwners.contains(Owner);
			}
			if (!It->second) Targets.insert(Edge.TargetPath.GetAssetPath());
		}
		return Targets;
	}

	auto ReadAssetPackageReferences(std::string_view PhysicalPath, const FPackagePath& PackagePath)
		-> std::expected<FAssetPackageReferences, UnifiedError::FError>
	{
		ObjectPackage::FLinkerTables Linker;
		auto Fingerprint = ReadPackageTables(PhysicalPath, PackagePath, Linker);
		if (!Fingerprint) return std::unexpected(std::move(Fingerprint.error()));
		FAssetPackageReferences Result{*Fingerprint};
		if (auto Read = AssetPrivate::TaggedPackage::ExtractReferences(Linker, *Fingerprint, Result.Edges); !Read)
			return std::unexpected(std::move(Read.error()));
		return Result;
	}
}
