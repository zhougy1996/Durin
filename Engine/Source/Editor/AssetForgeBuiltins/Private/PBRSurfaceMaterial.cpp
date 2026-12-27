#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialExpressionRecipeBuilder.h"

namespace Durin::AssetForge::Builtins
{
	auto MakePBRSurfaceMaterialMRExpressions(EPBRMapLayout Layout) -> FMaterialExpressionRecipe
	{
		FMaterialExpressionRecipe Recipe;
		Recipe.OutputPosition = {1600, 400};
		Private::FMaterialExpressionRecipeBuilder B{Recipe, MaterialParameters::GetPBRParameterId};
		DMaterialExpressionTextureSampleParameter2D* BaseColor = nullptr;
		int32 Row = 0;
		for (const auto& Entry : Private::SurfaceProperties)
		{
			const auto Role = Entry.Property;
			const auto Default = Role == EMaterialProperty::MP_BaseColor ? FMaterialProgramLiteral{.5f, .5f, .5f}
				: FMaterialAttributeDefinitionMap::Find(Role)->DefaultValue;
			const auto Factor = B.Factor(Entry, 640, Row, Default);
			auto* Texture = BaseColor;
			uint8 OutputIndex = Entry.Channel;
			if (!Entry.UsesBaseAlpha())
			{
				if (Layout == EPBRMapLayout::SeparateRed &&
					(Role == EMaterialProperty::MP_Metallic || Role == EMaterialProperty::MP_Roughness))
					OutputIndex = Private::RedChannel;
				const auto Channel = B.UVChannel(Entry, -2920, Row, 0);
				const auto Scale = B.UVScale(Entry, -2920, Row + 130, {1, 1});
				const auto Offset = B.UVOffset(Entry, -2920, Row + 260, {});
				const auto Rotation = B.UVRotation(Entry, -2920, Row + 390, 0);
				const auto UV = B.TransformUV(-2600, Row, Channel, Scale, Offset, Rotation);
				Texture = B.Texture(Entry, 0, Row, nullptr, Entry.Usage, UV, OutputIndex);
				if (Role == EMaterialProperty::MP_BaseColor) BaseColor = Texture;
			}
			const FMaterialExpressionInput Sample{Texture, OutputIndex};
			auto& Output = Recipe.Outputs.Get(Role).Connection;
			if (Role == EMaterialProperty::MP_Normal)
			{
				auto* N = B.Add<DMaterialExpressionBlendNormalsRNM>(960, Row);
				N->Base = Factor; N->Detail = Sample; Output = {N};
			}
			else
			{
				auto* N = B.Add<DMaterialExpressionMultiply>(960, Row);
				N->A = Factor; N->B = Sample; Output = {N};
			}
			Row += 900;
		}
		return Recipe;
	}
}
