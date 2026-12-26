#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Deformation can flip the front face or prevent a single cull direction.
	struct FMeshDeformationRasterState
	{
		bool bReverseCulling = false;
		bool bOrientationChanging = false;
		auto IsReverseCulling(bool bMirrored) const -> bool { return bMirrored != bReverseCulling; }
		bool operator==(const FMeshDeformationRasterState&) const = default;
	};
}
