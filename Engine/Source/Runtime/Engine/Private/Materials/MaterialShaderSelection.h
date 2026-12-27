#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	struct FMaterialShaderEntryDescriptor;

	struct FMaterialEntryRootSelection
	{
		std::vector<FGuid> Attributes;
		std::vector<FGuid> CustomOutputs;
		auto GetRequiredIDs() const -> std::vector<FGuid>;
	};
	auto ResolveMaterialEntryRoots(const FMaterialShaderEntryDescriptor& Entry,
		const FMaterialStaticProperties& Properties) -> FMaterialEntryRootSelection;

	auto MaterialBindingSignature(const FMaterialShaderEntryDescriptor& Descriptor, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> FXxHash128;
	auto CheckCookedMaterialEntries(FMaterialShaderMap& Map) -> FMaterialLayoutValidationResult;

	auto DescribeMaterialEntry(const FMaterialShaderVariant& Variant, const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties, FShaderTargetIdentity Target) -> FMaterialShaderEntryRequest;
}
