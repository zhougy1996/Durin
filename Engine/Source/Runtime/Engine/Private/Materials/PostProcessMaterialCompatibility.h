#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	inline auto CanBlendPostProcessPrograms(const FMaterialShaderMap* A, const FMaterialShaderMap* B) -> bool
	{
		if (!A || !B) return false;
		// Selected program identity includes the active binding layouts and static configuration.
		if (!A->MaterialIdentity.IsZero() && !B->MaterialIdentity.IsZero())
			return A->MaterialIdentity == B->MaterialIdentity;
		// Cooked maps retain the map ID but omit translation identities.
		return A->ShaderMapId.IsValid() && A->ShaderMapId == B->ShaderMapId;
	}
}
