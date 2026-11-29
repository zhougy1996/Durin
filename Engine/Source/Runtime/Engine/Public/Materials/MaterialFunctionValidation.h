#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin
{
	class DMaterialFunctionInterface;
	class DMaterialExpressionFunctionCall;

	enum class EMaterialFunctionValidationMode : uint8 { Compilation, Editing };

	// Editing permits unfinished wiring; both modes enforce dependency bounds and cycles.
	// Publishes stamps only on success.
	ENGINE_API auto ValidateMaterialFunctionDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		std::vector<FMaterialFunctionOwnerStamp>& OutOwners,
		EMaterialFunctionValidationMode Mode = EMaterialFunctionValidationMode::Compilation) -> FMaterialProgramValidationResult;
	ENGINE_API auto ValidateMaterialFunctionCallSignature(const DMaterialExpressionFunctionCall& Call,
		const FMaterialFunctionSignature& Signature,
		EMaterialFunctionValidationMode Mode = EMaterialFunctionValidationMode::Compilation) -> FMaterialProgramValidationResult;

}
