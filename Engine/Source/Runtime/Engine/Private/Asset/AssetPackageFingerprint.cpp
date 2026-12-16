#include "AssetPackageFingerprintInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/PackageEditing.h"
#include "DObject/PackageFormat.h"
#include "Misc/FileTime.h"

namespace Durin
{
	auto AssetPrivate::ReadPackageTimestamp(const std::filesystem::path& Path) -> std::expected<int64, UnifiedError::FError>
	{
		std::error_code ErrorCode;
		const auto LastWriteTime = std::filesystem::last_write_time(Path, ErrorCode);
		if (ErrorCode)
			return std::unexpected(UnifiedError::FError{PackageReadErrors::IoError, std::format(
				"Failed to read the last-write time for asset package {}.", Path.generic_string())});
		return FileTime::ToStableTicks(LastWriteTime);
	}

	auto FingerprintAssetPackageBytes(std::string_view PhysicalPath, FByteView Bytes,
		FAssetPackageFingerprint& OutFingerprint) -> std::expected<void, UnifiedError::FError>
	{
		const std::filesystem::path Path(PhysicalPath);
		auto Timestamp = AssetPrivate::ReadPackageTimestamp(Path);
		if (!Timestamp) return std::unexpected(Timestamp.error());
		uint32 ReaderVersion = 0;
		if (Path.extension() == ".dasset")
		{
			ObjectPackage::FPackageFileSummary Summary;
			if (auto Result = Summary.Read(Bytes, Bytes.size()); !Result)
				return std::unexpected(UnifiedError::FError{Result.Reason == ObjectPackage::EPackageReaderReason::UnsupportedVersion
					? PackageReadErrors::UnsupportedVersion : PackageReadErrors::CorruptFile,
					ObjectPackage::FormatPackageError(Result)});
			if (!Summary.VerifyHeader(Bytes.first(Summary.ImportOffset)))
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid package header digest."});
			ReaderVersion = ObjectPackage::DastFormatVersion;
		}
		OutFingerprint = {
			.FileSize = Bytes.size(),
			.LastWriteTimeTicks = *Timestamp,
			.ContentHash = FXxHash128::HashBuffer(Bytes),
			.ReaderVersion = ReaderVersion};
		return {};
	}

}
