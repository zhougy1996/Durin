#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin
{
	class DMaterialFunctionInterface;

	enum class EMaterialFunctionValidationMode : uint8 { Compilation, Editing };

	// Editing permits unfinished wiring; both modes enforce dependency bounds and cycles.
	// Reject references to the prospective owner before committing graph edits.
	ENGINE_API auto ValidateMaterialFunctionDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		EMaterialFunctionValidationMode Mode = EMaterialFunctionValidationMode::Compilation,
		std::string_view OwnerPath = {}) -> FMaterialProgramValidationResult;
}
