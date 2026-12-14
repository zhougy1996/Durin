#pragma once
#include "Materials/MaterialTranslatedProgram.h"

namespace Durin::MaterialBuildPrivate
{
	auto HashMaterialInput(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment, const FMaterialShaderEntrySet& Entries) -> FXxHash128;
}
