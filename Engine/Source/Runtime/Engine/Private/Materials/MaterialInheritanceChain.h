#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	// One synchronous query. Instances are ordered from the leaf towards the root.
	struct FMaterialInheritanceChain
	{
		explicit FMaterialInheritanceChain(const DMaterialInterface& Material);

		auto Instances() const -> std::span<const DMaterialInstance* const> { return {Parents.data(), Count}; }
		auto ResolveProperties(FMaterialPropertySources* Sources = nullptr) const -> std::expected<FResolvedMaterialProperties, std::string>;
		auto ResolveParameter(const FMaterialParameterMetadata& Definition) const -> FMaterialParameterMetadata;

		const DMaterial* Root = nullptr;

	private:
		std::array<const DMaterialInstance*, MaterialMaximumParentDepth - 1> Parents;
		size_t Count = 0;
	};
}
