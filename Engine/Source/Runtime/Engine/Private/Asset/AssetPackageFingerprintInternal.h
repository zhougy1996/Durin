#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"

namespace Durin::AssetPrivate
{
	auto ReadPackageTimestamp(const std::filesystem::path& Path) -> std::expected<int64, UnifiedError::FError>;
}
