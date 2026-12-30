#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"

namespace Durin
{
	struct FMaterialShaderMapLayout;

	struct FMaterialShaderMapInputs
	{
		FMaterialShaderMapId Id;
		FMaterialShaderSelectionContext Selection;
		std::shared_ptr<const FMaterialShaderMapLayout> Layout;
		FMaterialResourceLimits ResourceLimits;
		std::map<std::string, bool> StaticBools;
		std::vector<FMaterialCompilerDependency> Dependencies;
	};

	auto ResolveMaterialShaderMapInputs(const DMaterialInterface& Material, const FMaterialCompilationConfiguration& Configuration,
		std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<FMaterialShaderMapInputs, std::string>;
	auto ResolveMaterialCollection(const DMaterialInterface& Material, const FMaterialParameterCollectionLayout& Schema)
		-> std::expected<FMaterialParameterCollectionLayout, std::string>;
}
#endif
