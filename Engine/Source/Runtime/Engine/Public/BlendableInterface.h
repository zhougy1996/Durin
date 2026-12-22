#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "BlendableInterface.gen.h"

namespace Durin
{
	// Match UE 5.8 location values. Numeric order is independent of pass order.
	DENUM()
	enum class EBlendableLocation : uint8
	{
		BL_SceneColorAfterTonemapping = 0,
		BL_SceneColorAfterDOF = 1,
		BL_SceneColorBeforeDOF = 2,
		BL_ReplacingTonemapper = 3,
		BL_SSRInput = 4,
		BL_TranslucencyAfterDOF = 5,
		BL_SceneColorBeforeBloom = 6,
	};
}
