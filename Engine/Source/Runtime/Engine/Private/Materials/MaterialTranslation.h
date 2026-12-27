#pragma once
#include "MaterialTranslatedProgram.h"

#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	ENGINE_API auto TranslateValidatedMaterialGraph(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		FMaterialShaderMapLayoutPtr Selection, FMaterialShaderMapId AdmittedId) -> FMaterialTranslatedProgram;
}
#endif
