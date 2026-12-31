#pragma once

#include "CoreMinimal.h"
#include "Shader/MaterialShader.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin
{
	struct FMaterialShaderEntryDescriptor;

	auto ValidateCookedMaterial(const FMaterialShaderMap& Map) -> bool;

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
		std::span<const FMaterialParameterCollectionLayout> Collections,
		std::string* OutSource = nullptr) -> std::vector<FShaderParameterField>;
	auto MaterialBindingSignature(const FMaterialShaderEntryDescriptor& Descriptor, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> FXxHash128;
}
