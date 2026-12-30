#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialParameterTypes.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialProperties.h"

namespace Durin::AssetForge::Builtins::Private
{
	inline constexpr uint8 RedChannel = 2;
	inline constexpr uint8 AlphaChannel = 5;

	struct FSurfaceProperty
	{
		EMaterialProperty Property;
		const char* Name;
		const char* DisplayName;
		ETextureUsage Usage;
		uint8 Channel;
		int32 SortOrder;
		EMaterialTextureFallback Fallback = EMaterialTextureFallback::White;

		auto UsesBaseAlpha() const -> bool
		{
			return Property == EMaterialProperty::MP_Opacity || Property == EMaterialProperty::MP_OpacityMask;
		}

		auto TextureSuffix(uint8 OutputIndex) const -> const char*
		{
			return OutputIndex == RedChannel && Channel != RedChannel ? "RedTexture" : "Texture";
		}

		auto Factor(const FMaterialProgramLiteral& Value) const -> FMaterialParameterValue
		{
			return GetMaterialSurfaceOutputType(Property) == EMaterialProgramValueType::Float3
				? FMaterialParameterValue::MakeVector4({Value.X, Value.Y, Value.Z, Value.W})
				: FMaterialParameterValue::MakeScalar(Value.X);
		}
	};

	inline constexpr auto SurfaceProperties = std::to_array<FSurfaceProperty>({
		{EMaterialProperty::MP_BaseColor, "BaseColor", "Base Color", ETextureUsage::Color, 1, 0},
		{EMaterialProperty::MP_Normal, "Normal", "Normal", ETextureUsage::Normal, 1, 7, EMaterialTextureFallback::FlatRGNormal},
		{EMaterialProperty::MP_Metallic, "Metallic", "Metallic", ETextureUsage::DataMask, 4, 14},
		{EMaterialProperty::MP_Roughness, "Roughness", "Roughness", ETextureUsage::DataMask, 3, 21},
		{EMaterialProperty::MP_AmbientOcclusion, "AmbientOcclusion", "Ambient Occlusion", ETextureUsage::DataMask, RedChannel, 28},
		{EMaterialProperty::MP_EmissiveColor, "Emissive", "Emissive", ETextureUsage::Color, 1, 35},
		{EMaterialProperty::MP_Opacity, "Opacity", "Opacity", ETextureUsage::Color, AlphaChannel, 42},
		{EMaterialProperty::MP_OpacityMask, "OpacityMask", "Opacity Mask", ETextureUsage::Color, AlphaChannel, 49},
	});
}
