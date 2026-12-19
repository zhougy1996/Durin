#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/References.h"
#include "AssetTools/ProjectReferences.h"

namespace Durin::AssetToolsPrivate
{
	auto RemoveRedirectors(std::span<const FPackagePath> Paths, const FAssetRegistrySnapshot& Snapshot,
		FProjectReferences& Settings) -> std::optional<UnifiedError::FError>;
}
