#include "AssetPackageFingerprintInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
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
}
