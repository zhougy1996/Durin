#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderParameterSchema.h"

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

	// Generated uniforms and the registered pass and factory declarations compose here.
	struct FMaterialParameterSchema
	{
		FXxHash128 Identity{};
		std::vector<FShaderParameterField> Fields;
	};

	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FMaterialParameterSchema& Schema,
		EShaderFrequency Frequency)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	struct FMaterialParameterSchemas
	{
		FMaterialParameterSchema Base;
		std::map<std::string, FMaterialParameterSchema, std::less<>> ByType;

		auto FindOrBuild(const std::string& Type, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
			-> std::expected<const FMaterialParameterSchema*, std::string>;
	};

	auto DescribeMaterialEntry(const FMaterialShaderVariant& Variant, const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties, FShaderTargetIdentity Target) -> FMaterialShaderEntryRequest;
}
