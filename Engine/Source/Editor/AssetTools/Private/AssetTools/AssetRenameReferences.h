#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "AssetTools/ProjectReferences.h"

namespace Durin::AssetToolsPrivate
{
	auto RemoveRedirectors(std::span<const FPackagePath> Paths,
		FProjectReferences& Settings) -> std::optional<UnifiedError::FError>;
}
