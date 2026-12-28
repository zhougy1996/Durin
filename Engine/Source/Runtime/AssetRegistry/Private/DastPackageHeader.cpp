#include "Misc/PackageWriter.h"
#include "Misc/PackageFilePath.h"
#include "AssetRegistry/PackageHeader.h"

#include "DObject/PackageFormat.h"
#include "Serialization/BinaryFormat.h"

namespace Durin
{
	namespace
	{
		auto Error(EAssetRegistryError Code, FAssetRegistryErrorContext Context) -> FAssetRegistryResult
		{
			return {Code, std::move(Context)};
		}

		auto ReaderError(FByteView Bytes, const ObjectPackage::FPackageReaderResult& Diagnostic) -> FAssetRegistryResult
		{
			if (Diagnostic.Reason == ObjectPackage::EPackageReaderReason::UnsupportedVersion)
			{
				uint32 Version = 0;
				if (!ReadLittleEndianAt(Bytes, 4, Version)) return Error(EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::Reader, .ReaderCause = Diagnostic});
				return Error(EAssetRegistryError::UnsupportedVersion,
					{.Reason = EAssetRegistryFailure::UnsupportedVersion, .Actual = Version, .ReaderCause = Diagnostic});
			}
			return Error(EAssetRegistryError::CorruptFile,
				{.Reason = EAssetRegistryFailure::Reader, .ReaderCause = Diagnostic});
		}
	}

	auto FAssetPackageHeader::FromMetadata(ObjectPackage::FPackageMetadata Registry) -> FAssetPackageHeader
	{
		FAssetPackageHeader Header{
			.PackagePath = Registry.PackagePath,
			.PackageFlags = Registry.Summary.PackageFlags,
			.FormatVersion = ObjectPackage::DastFormatVersion,
			.ObjectCount = Registry.Summary.ExportCount,
			.BulkSegmentExtent = Registry.Summary.BulkDataSize,
			.BulkSegmentDigest = Registry.Summary.BulkDataHash,
			.SourceMetadata = {Registry.Summary.SavedHash, std::move(Registry.ExportClasses), std::move(Registry.CustomVersions)},
			.BytesRead = Registry.Summary.ImportOffset};
		Header.TopLevelAssets.reserve(Registry.TopLevelAssets.size());
		for (auto& Asset : Registry.TopLevelAssets)
			Header.TopLevelAssets.push_back({.AssetPath = std::move(Asset.AssetPath),
				.AssetClassName = std::move(Asset.AssetClassName),
				.RedirectDestination = std::move(Asset.RedirectDestination),
				.PrimaryAssetId = Asset.PrimaryAssetId,
				.AssetBundleData = std::move(Asset.AssetBundleData),
				.TagsAndValues = std::move(Asset.TagsAndValues)});
		Header.Dependencies = std::move(Registry.HardPackageDependencies);
		Header.SoftDependencies = std::move(Registry.SoftPackageDependencies);
		Header.BuildDependencies = std::move(Registry.BuildPackageDependencies);
		Header.SearchableNames = std::move(Registry.SearchableNames);
		return Header;
	}

	auto ReadAssetPackageHeaderBytes(FByteView FrontMatter,
		uint64 PhysicalFileBytes, uint64 PhysicalBulkBytes,
		const FPackagePath& PackagePath, FAssetPackageHeader& OutHeader, std::optional<bool> ExpectedCooked)
		-> FAssetRegistryResult
	{
		OutHeader = {};
		if (!PackagePath.IsValid())
			return Error(EAssetRegistryError::InvalidPath,
				{.Reason = EAssetRegistryFailure::InvalidPackageIdentity});

		ObjectPackage::FPackageMetadata Registry;
		if (auto Result = ObjectPackage::ReadPackageRegistry(FrontMatter, PhysicalFileBytes,
			PhysicalBulkBytes, PackagePath, Registry); !Result)
			return ReaderError(FrontMatter, Result);

		if (ExpectedCooked && Registry.Summary.bCooked != *ExpectedCooked)
			return Error(EAssetRegistryError::CorruptFile, {.Reason = EAssetRegistryFailure::InvalidHeaderAssets});
		auto Header = FAssetPackageHeader::FromMetadata(std::move(Registry));
		if (!ValidateMapExports(Header.PackageFlags, Header.TopLevelAssets).value_or(true)
			|| !ArePackageAssetsValid(Header.TopLevelAssets, PackagePath,
			Header.ObjectCount, Header.Dependencies))
			return Error(EAssetRegistryError::CorruptFile,
				{.Reason = EAssetRegistryFailure::InvalidHeaderAssets});
		OutHeader = std::move(Header);
		return {};
	}

	auto ReadAssetPackageHeader(std::string_view PhysicalPath,
		const FPackagePath& PackagePath, FAssetPackageHeader& OutHeader)
		-> FAssetRegistryResult
	{
		auto Access = FPackageFileAccess::TryReadPackage(std::filesystem::path(PhysicalPath));
		if (!Access) return Error(EAssetRegistryError::IoError, {.Reason = EAssetRegistryFailure::WriteInProgress});
		OutHeader = {};
		std::ifstream Stream(
			std::filesystem::path(PhysicalPath), std::ios::binary | std::ios::ate);
		if (!Stream)
			return Error(EAssetRegistryError::IoError,
				{.Reason = EAssetRegistryFailure::OpenFailed, .Path = std::string(PhysicalPath)});
		const auto End = Stream.tellg();
		if (End < 0)
			return Error(EAssetRegistryError::IoError,
				{.Reason = EAssetRegistryFailure::SizeFailed, .Path = std::string(PhysicalPath)});
		const uint64 FileSize = static_cast<uint64>(End);
		if (FileSize > ObjectPackage::DastMaximumPackageBytes)
			return Error(EAssetRegistryError::CorruptFile,
				{.Reason = EAssetRegistryFailure::FileTooLarge, .Actual = FileSize, .Expected = ObjectPackage::DastMaximumPackageBytes});
		Stream.seekg(0);
		const uint64 InitialSize = std::min<uint64>(
			FileSize, ObjectPackage::FPackageFileSummary::SerializedSize);
		FByteBuffer Bytes(static_cast<size_t>(InitialSize));
		if (InitialSize != 0)
		{
			Stream.read(reinterpret_cast<char*>(Bytes.data()),
				static_cast<std::streamsize>(InitialSize));
			if (!Stream)
				return Error(EAssetRegistryError::IoError,
					{.Reason = EAssetRegistryFailure::ReadFailed, .Path = std::string(PhysicalPath)});
		}
		ObjectPackage::FPackageFileSummary Summary;
		if (auto Result = Summary.Read(Bytes, FileSize); !Result)
			return ReaderError(Bytes, Result);
		const uint64 HeaderBytes = Summary.ImportOffset;
		if (HeaderBytes > Bytes.size())
		{
			const size_t Previous = Bytes.size();
			Bytes.resize(static_cast<size_t>(HeaderBytes));
			Stream.read(reinterpret_cast<char*>(Bytes.data() + Previous),
				static_cast<std::streamsize>(HeaderBytes - Previous));
			if (!Stream)
				return Error(EAssetRegistryError::IoError,
					{.Reason = EAssetRegistryFailure::ReadFailed, .Path = std::string(PhysicalPath)});
		}

		uint64 BulkBytes = 0;
		auto BulkPath = PackageFiles::Bulk(PhysicalPath);
		std::error_code BulkEc;
		if (std::filesystem::exists(BulkPath, BulkEc))
		{
			const uintmax_t Extent = std::filesystem::file_size(BulkPath, BulkEc);
			if (BulkEc || Extent > ObjectPackage::DastMaximumBulkBytes)
				return Error(EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::BulkTooLarge, .Path = BulkPath.generic_string(),
					.Actual = Extent, .Expected = ObjectPackage::DastMaximumBulkBytes, .SystemError = BulkEc});
			BulkBytes = static_cast<uint64>(Extent);
		}
		FAssetRegistryResult Result = ReadAssetPackageHeaderBytes(
			Bytes, FileSize, BulkBytes, PackagePath, OutHeader);
		if (Result && (!MatchesPackageExtension(PhysicalPath, OutHeader.PackageFlags)
			|| PackageFiles::CheckAlternate(PhysicalPath)))
		{
			OutHeader = {};
			return Error(EAssetRegistryError::CorruptFile,
				{.Reason = EAssetRegistryFailure::InvalidHeaderAssets, .Path = std::string(PhysicalPath)});
		}
		if (Result) OutHeader.FileBytesRead = HeaderBytes;
		else if (Result.Context.Path.empty()) Result.Context.Path = PhysicalPath;
		return Result;
	}
}
