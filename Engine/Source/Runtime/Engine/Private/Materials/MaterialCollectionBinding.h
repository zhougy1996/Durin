#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"
namespace Durin { class DMaterialInterface; }
namespace Durin::MaterialBuildPrivate
{
	enum class EMaterialCollectionSource { RequestSnapshot, LiveObjects };

	// Fill one consumer's program from its request and the shared shader map.
	ENGINE_API auto BindMaterialShaderMap(FMaterialProgram& Program, std::shared_ptr<const FMaterialShaderMap> ShaderMap,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> Collections,
		EMaterialCollectionSource Source,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics, const DMaterialInterface* ExpressionOwner = nullptr) -> bool;
}
