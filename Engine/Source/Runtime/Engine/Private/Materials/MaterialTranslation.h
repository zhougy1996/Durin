#pragma once
#include "MaterialTranslatedProgram.h"

#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	struct FTranslationStats { uint64 Producers, ProducerMicroseconds, GameThreadProducers; };
	ENGINE_API auto GetTranslationStats() -> FTranslationStats;
	auto TranslateValidatedMaterialGraph(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		FMaterialShaderMapLayoutPtr Selection, FXxHash128 InputIdentity, FMaterialShaderMapId AdmittedId, const FMaterialShaderMap* Reusable) -> FMaterialTranslatedProgram;
	ENGINE_API auto TranslateMaterialInput(const MIR::FCompilerInput& Input, FMaterialShaderMapLayoutPtr Selection = {},
		FXxHash128 InputIdentity = {}) -> FMaterialTranslatedProgram;
}
#endif
