#pragma once

#include "CoreMinimal.h"

#include "Asset/AssetWriteErrors.h"

namespace Durin
{
	struct FAssetMutationResultDetails
	{
		std::expected<void, UnifiedError::FError> Result;
		std::vector<std::filesystem::path> AffectedFiles;
		std::vector<std::filesystem::path> BackupLocations;
	};

} // namespace Durin
