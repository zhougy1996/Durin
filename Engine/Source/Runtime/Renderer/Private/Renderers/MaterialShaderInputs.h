#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialProperties.h"

namespace Durin::MaterialShaderInputs
{
	inline auto WorldPositionOffset(const FMaterialStaticProperties&) -> std::vector<EMaterialProperty>
	{
		return {EMaterialProperty::MP_WorldPositionOffset};
	}

	inline auto PostProcess(const FMaterialStaticProperties& Properties) -> std::vector<EMaterialProperty>
	{
		return FMaterialAttributeDefinitionMap::GetActiveProperties(EMaterialDomain::PostProcess, Properties);
	}

	inline auto OpacityMask(const FMaterialStaticProperties& Properties) -> std::vector<EMaterialProperty>
	{
		if (Properties.BlendMode == EMaterialBlendMode::Masked) return {EMaterialProperty::MP_OpacityMask};
		return {};
	}

	inline auto SurfacePixel(const FMaterialStaticProperties& Properties) -> std::vector<EMaterialProperty>
	{
		auto Inputs = FMaterialAttributeDefinitionMap::GetActiveProperties(EMaterialDomain::Surface, Properties);
		std::erase(Inputs, EMaterialProperty::MP_WorldPositionOffset);
		return Inputs;
	}

	inline auto LitSurface(const FMaterialStaticProperties& Properties) -> std::vector<EMaterialProperty>
	{
		auto Inputs = SurfacePixel(Properties);
		std::erase(Inputs, EMaterialProperty::MP_Refraction);
		return Inputs;
	}
}
