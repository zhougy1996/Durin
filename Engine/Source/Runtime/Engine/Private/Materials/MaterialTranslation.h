#pragma once
#include "MaterialTranslatedProgram.h"

#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	auto TranslateValidatedMaterialGraph(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		FMaterialShaderMapLayoutPtr Selection, FXxHash128 InputIdentity, FMaterialShaderMapId AdmittedId, const FMaterialShaderMap* Reusable) -> FMaterialTranslatedProgram;
	ENGINE_API auto TranslateMaterialInput(const MIR::FCompilerInput& Input, FMaterialShaderMapLayoutPtr Selection = {},
		FXxHash128 InputIdentity = {}) -> FMaterialTranslatedProgram;
}
#endif
