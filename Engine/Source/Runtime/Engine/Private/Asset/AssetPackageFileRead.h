#pragma once

#include "CoreMinimal.h"
#include "Misc/PackageFilePath.h"

#include "Asset/LoadErrors.h"
#include "DObject/AssetPath.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetPrivate
{
	inline auto MakePackageFileReadError(const FPackagePath& Package, std::string File,
		const std::error_code& NativeError, std::string Message) -> UnifiedError::FError
	{
		UnifiedError::FError Error{
			NativeError == std::errc::no_such_file_or_directory ? AssetLoadErrors::NotFound : PackageReadErrors::IoError,
			std::move(Message)};
		Error.PushContext("package", Package.ToString()).PushContext("file", std::move(File));
		return Error;
	}

	inline auto ReadPackageBulkSize(const FPackagePath& Package, std::string_view MainFile)
		-> std::expected<uint64, UnifiedError::FError>
	{
		auto BulkFile = PackageFiles::Bulk(MainFile);
		std::error_code Error;
		if (std::filesystem::is_regular_file(BulkFile, Error))
		{
			const auto Size = std::filesystem::file_size(BulkFile, Error);
			if (!Error) return Size;
		}
		if (!Error || Error == std::errc::no_such_file_or_directory) return 0;
		return std::unexpected(MakePackageFileReadError(Package, BulkFile.string(), Error,
			"Could not inspect bulk companion: " + Error.message()));
	}
}
