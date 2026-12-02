#pragma once
#include "Materials/MaterialTranslatedProgram.h"

namespace Durin::MaterialBuildPrivate
{
	auto HashMaterialInput(const MIR::FCompilerInput& Input, const FMaterialShaderEntrySet& Entries) -> FXxHash128;
}
