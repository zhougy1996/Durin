#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"

namespace Durin::AssetForge::Builtins::Private
{
	struct FSurfaceProperty
	{
		EMaterialProperty Property;
		const char* Name;
		const char* DisplayName;
		ETextureUsage Usage;
		uint8 Channel;
		int32 SortOrder;
		EMaterialTextureFallback Fallback = EMaterialTextureFallback::White;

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
		{EMaterialProperty::MP_AmbientOcclusion, "AmbientOcclusion", "Ambient Occlusion", ETextureUsage::DataMask, 2, 28},
		{EMaterialProperty::MP_EmissiveColor, "Emissive", "Emissive", ETextureUsage::Color, 1, 35, EMaterialTextureFallback::Black},
		{EMaterialProperty::MP_Opacity, "Opacity", "Opacity", ETextureUsage::DataMask, 5, 42},
		{EMaterialProperty::MP_OpacityMask, "OpacityMask", "Opacity Mask", ETextureUsage::DataMask, 2, 49},
	});
}
