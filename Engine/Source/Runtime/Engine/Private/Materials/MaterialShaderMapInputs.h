#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialInheritanceChain.h"
#include "Materials/MaterialCompilationConfiguration.h"

namespace Durin
{
	struct FMaterialShaderMapLayout;
	struct FMaterialCachedExpressionData;

	struct FMaterialShaderMapInputs
	{
		FMaterialShaderMapId Id;
		FMaterialShaderSelectionContext Selection;
		std::shared_ptr<const FMaterialShaderMapLayout> Layout;
		FMaterialResourceLimits ResourceLimits;
		std::map<std::string, bool> StaticBools;
		std::vector<FMaterialCompilerDependency> Dependencies;
	};

	// Shared by all configurations of a single compile or cook request.
	struct FMaterialShaderMapSource
	{
		explicit FMaterialShaderMapSource(const DMaterialInterface& Material);

		auto BuildInputs(const FMaterialCompilationConfiguration& Configuration,
			std::optional<FShaderTargetIdentity> CookTarget = {}) const -> std::expected<FMaterialShaderMapInputs, std::string>;

		FMaterialInheritanceChain Chain;
		std::shared_ptr<const FMaterialCachedExpressionData> Summary;
		std::expected<FResolvedMaterialProperties, std::string> Properties;
		bool bOwnsShaders;
		std::map<std::string, bool> StaticBools;
	};

	auto ResolveMaterialCollection(const DMaterialInterface& Material, const FMaterialParameterCollectionLayout& Schema)
		-> std::expected<FMaterialParameterCollectionLayout, std::string>;
}
#endif
