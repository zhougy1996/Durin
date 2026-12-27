#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialTranslatedProgram.h"

namespace Durin::MaterialBuildPrivate
{
	auto HashMaterialNode(const MIR::FValue& Node) -> uint64;
	auto HashSelectedMaterial(const MIR::FModule& Module, const FLinkedMaterialEvaluation& Evaluation, FXxHash128 Configuration) -> FXxHash128;
	auto HashMaterialInput(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment, const FMaterialShaderEntrySet& Entries) -> FXxHash128;
}
