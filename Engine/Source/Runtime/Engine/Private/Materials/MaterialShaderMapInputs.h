#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMap.h"
#include "MaterialInheritanceChain.h"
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

	// Shared by all configurations of a single compile or cook request.
	struct FMaterialShaderMapSource
	{
		explicit FMaterialShaderMapSource(const DMaterialInterface& Material)
			: Chain(Material), Properties(Chain.ResolveProperties()) {}

		auto BuildInputs(const FMaterialCompilationConfiguration& Configuration,
			std::optional<FShaderTargetIdentity> CookTarget = {}) const -> std::expected<FMaterialShaderMapInputs, std::string>;

		FMaterialInheritanceChain Chain;
		std::expected<FResolvedMaterialProperties, std::string> Properties;
	};

	auto ResolveMaterialCollection(const DMaterialInterface& Material, const FMaterialParameterCollectionLayout& Schema)
		-> std::expected<FMaterialParameterCollectionLayout, std::string>;
}
#endif
