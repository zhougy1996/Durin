#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	// One synchronous query. Instances are ordered from the leaf towards the root.
	struct FMaterialInheritanceChain
	{
		ENGINE_API explicit FMaterialInheritanceChain(const DMaterialInterface& Material);

		auto Instances() const -> std::span<const DMaterialInstance* const> { return Parents.View(); }
		auto HasCycle() const -> bool { return bCycle; }
		ENGINE_API auto ResolveProperties(FMaterialPropertySources* Sources = nullptr) const -> std::expected<FResolvedMaterialProperties, std::string>;
		ENGINE_API auto ResolveParameter(const FMaterialParameterMetadata& Definition) const -> FMaterialParameterMetadata;

		// Visits declared keys only. Keep the authored default separate from the effective value.
		ENGINE_API void VisitParameters(const std::function<void(const FMaterialParameterMetadata&, const FMaterialParameterMetadata&)>& Visit,
			std::optional<EMaterialParameterType> Type = {}) const;

		const DMaterial* Root = nullptr;

	private:
		TInlineArray<const DMaterialInstance*, 16> Parents;
		bool bCycle = false;
	};
}
