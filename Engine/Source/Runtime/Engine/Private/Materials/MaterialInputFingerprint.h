#pragma once
#include "Materials/MaterialTranslatedProgram.h"

namespace Durin::MaterialBuildPrivate
{
	auto AppendMaterialIRFingerprint(FXxHash128Builder& Hash, const MIR::FModule& IR) -> bool;
	auto HashMaterialInput(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment, const FMaterialShaderEntrySet& Entries) -> FXxHash128;
}
