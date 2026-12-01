#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"

namespace Durin::AssetForge::Builtins
{
	ASSETFORGEBUILTINS_API auto IsOneTimeModelSource(std::string_view Path) -> bool;
	ASSETFORGEBUILTINS_API auto IsOneTimeModelImportedAsset(const DObject& Object) -> bool;
	inline constexpr std::string_view ModelOneTimeImportDiagnostic =
		"glTF / GLB / FBX assets support one-time import only. Import into a new destination instead of reimporting.";
}
