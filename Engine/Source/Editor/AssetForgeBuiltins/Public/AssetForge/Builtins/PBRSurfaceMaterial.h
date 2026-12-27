#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"
#include "AssetForge/Builtins/MaterialExpressionRecipe.h"

namespace Durin::AssetForge::Builtins
{
	enum class EPBRMapLayout : uint8 { Packed, SeparateRed };
	// Base color supplies both alpha outputs. Independent scalar maps use red.
	ASSETFORGEBUILTINS_API auto MakePBRSurfaceMaterialMRExpressions(
		EPBRMapLayout Layout = EPBRMapLayout::Packed) -> FMaterialExpressionRecipe;
}
