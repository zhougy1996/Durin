#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin
{
	class DMaterialFunctionInterface;

	// Reject references to the prospective owner before committing graph edits.
	ENGINE_API auto ValidateMaterialFunctionDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		std::string_view OwnerPath = {}) -> FMaterialProgramValidationResult;
}
#endif
