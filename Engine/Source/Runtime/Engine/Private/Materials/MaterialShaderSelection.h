#pragma once

#include "CoreMinimal.h"
#include "Shader/MaterialShader.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderParameterMap.h"

namespace Durin
{
	struct FMaterialShaderEntryDescriptor;

	// Portable input to shader construction. Only Cook producers retain it after finalization.
	struct FMaterialShaderRecord
	{
		FMaterialShaderVariant Variant;
		FShaderBindingContent Bindings;
		uint32 ResourceIndex = INDEX_NONE_U32;
#if DURIN_WITH_EDITOR
		bool bUsesMaterialTime = false;
#endif
	};

	auto ValidateCookedMaterial(const FMaterialShaderMap& Map, std::span<const FMaterialShaderRecord> Shaders,
		size_t StageCount) -> bool;
	auto SelectMaterialShaderEntries(const FMaterialStaticProperties& Properties, EMaterialDomain Domain,
		const FMaterialShaderSelectionContext& Context) -> std::set<FMaterialShaderVariant>;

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
}
