#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	struct FMaterialShaderEntryDescriptor;

	auto SelectMaterialShaderEntries(const FMaterialStaticProperties& Properties, EMaterialDomain Domain,
		const FMaterialShaderSelectionContext& Context) -> FMaterialShaderEntrySet;

	struct FMaterialEntryRootSelection
	{
		std::vector<FGuid> Attributes;
		std::vector<FGuid> CustomOutputs;
		auto GetRequiredIDs() const -> std::vector<FGuid>;
	};
	auto ResolveMaterialEntryRoots(const FMaterialShaderEntryDescriptor& Entry,
		const FMaterialStaticProperties& Properties) -> FMaterialEntryRootSelection;

	// Generated uniforms and the registered pass and factory declarations compose here.
	auto BuildMaterialResourceDeclarations(const FUniformExpressionSet& Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> std::vector<FShaderParameterField>;
	auto MaterialBindingSignature(const FMaterialShaderEntryDescriptor& Descriptor, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> FXxHash128;
	auto CheckCookedMaterialEntries(FMaterialShaderMap& Map) -> FMaterialLayoutValidationResult;

	auto DescribeMaterialEntry(const FMaterialShaderVariant& Variant, const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties, FShaderTargetIdentity Target) -> FMaterialShaderEntryRequest;
}
