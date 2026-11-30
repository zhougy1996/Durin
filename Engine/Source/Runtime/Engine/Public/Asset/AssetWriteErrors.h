#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetWriteErrors
{
	inline constexpr UnifiedError::FErrorId InvalidPath{"AssetWrite", "InvalidPath"};
	inline constexpr UnifiedError::FErrorId AlreadyExists{"AssetWrite", "AlreadyExists"};
	inline constexpr UnifiedError::FErrorId NotFound{"AssetWrite", "NotFound"};
	inline constexpr UnifiedError::FErrorId IoError{"AssetWrite", "IoError"};
	inline constexpr UnifiedError::FErrorId InvalidData{"AssetWrite", "InvalidData"};
	inline constexpr UnifiedError::FErrorId InUse{"AssetWrite", "InUse"};
	inline constexpr UnifiedError::FErrorId StaleData{"AssetWrite", "StaleData"};
	inline constexpr UnifiedError::FErrorId ReadOnlyMode{"AssetWrite", "ReadOnlyMode"};
	inline constexpr UnifiedError::FErrorId Cancelled{"AssetWrite", "Cancelled"};
}
