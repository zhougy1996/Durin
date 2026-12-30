#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"
#include "Materials/MaterialAttributeValues.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialProperties.h"
#include "Texture/TextureDefines.h"
#include "AssetForge/Builtins/MaterialExpressionRecipe.h"

namespace Durin { class DTexture2D; }

namespace Durin::AssetForge::Builtins
{
	struct FImportedSurfaceSample
	{
		DTexture2D* Texture = nullptr;
		ETextureUsage Usage = ETextureUsage::Color;
		FMaterialProgramLiteral UVChannel;
		FMaterialProgramLiteral UVScale{1, 1};
		FMaterialProgramLiteral UVOffset;
		FMaterialProgramLiteral UVRotation;
		uint8 OutputIndex = 1;
	};
	struct FImportedSurface
	{
		FMaterialStaticProperties Properties;
		FMaterialAttributeValues Values;
		std::unordered_map<EMaterialProperty, FImportedSurfaceSample> Samples;
	};
	ASSETFORGEBUILTINS_API auto MakeImportedSurfaceRecipe(
		const FImportedSurface& Surface) -> FMaterialExpressionRecipe;
}
