#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"

#include "EngineAPI.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	ENGINE_API auto ValidateAssetPackageBytes(
		FByteView Bytes,
		const FPackagePath& PackagePath,
		FByteView BulkBytes = {}
	) -> std::expected<void, Durin::UnifiedError::FError>;
} // namespace Durin
