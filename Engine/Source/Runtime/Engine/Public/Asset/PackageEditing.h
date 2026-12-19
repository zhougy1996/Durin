#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"

#include "EngineAPI.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	// Emits one committed live identity event; file reconciliation does not repeat it.
	ENGINE_API auto PublishAssetRenamed(DObject& Asset, const FSoftObjectPath& OldPath) -> void;
	// Checks the live-load boundary, runtime lifecycle, and authored-package mode.
	// Call on the owner thread before preparing or publishing authored edits.
	ENGINE_API auto CheckAssetPackageMutationAllowed() -> std::expected<void, UnifiedError::FError>;
}
