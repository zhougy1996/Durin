#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "MaterialDomain.gen.h"

namespace Durin
{
	DENUM()
	enum class EMaterialDomain : uint8 { Surface = 0, PostProcess = 1 };

	DENUM()
	enum class EMaterialQualityLevel : uint8
	{
		Low,
		High,
	};

	ENGINE_API auto GetMaterialQualityLevel() -> EMaterialQualityLevel;
	ENGINE_API auto SetMaterialQualityLevel(EMaterialQualityLevel Quality) -> bool;

	DENUM()
	enum class EMaterialProperty : uint8
	{
		MP_BaseColor = 0, MP_Normal = 1, MP_Metallic = 2, MP_Roughness = 3,
		MP_AmbientOcclusion = 4, MP_EmissiveColor = 5, MP_Opacity = 6, MP_OpacityMask = 7,
		MP_WorldPositionOffset = 8, MP_Specular = 9, MP_ClearCoat = 10, MP_ClearCoatRoughness = 11,
		MP_Refraction = 12,
		MP_MaterialAttributes = 255,
	};
}
