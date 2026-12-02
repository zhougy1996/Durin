#pragma once
#include "MaterialTranslatedProgram.h"

#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	struct FTranslationStats { uint64 Producers, ProducerMicroseconds, GameThreadProducers; };
	ENGINE_API auto GetTranslationStats() -> FTranslationStats;
	ENGINE_API auto TranslateMaterialInput(const MIR::FCompilerInput& Input, FMaterialShaderSelection Selection = {},
		FXxHash128 InputIdentity = {}) -> FMaterialTranslatedProgram;
}
#endif
