#pragma once

#include "CoreMinimal.h"

#include "Misc/UnifiedError.h"

namespace Durin
{
	struct FAssetMutationResultDetails
	{
		std::optional<UnifiedError::FError> Error;
		std::vector<std::filesystem::path> BackupLocations;
	};

} // namespace Durin
