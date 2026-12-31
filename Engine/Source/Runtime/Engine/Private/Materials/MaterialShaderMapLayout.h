#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "RHIDefinitions.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"

#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderSelection.h"

namespace Durin
{
	inline constexpr std::string_view MaterialEnvironmentPath = "/Engine/MaterialCompilerEnvironment";
	struct FMaterialShaderMapLayout
	{
		struct FEntry
		{
			FShaderMapKey Key;
			FMaterialShaderEntryDescriptor Descriptor;
			FMaterialEntryRootSelection Roots;
			std::vector<std::string> SourceRoots;
			auto UsesSource(std::string_view Path) const -> bool
			{
				return Path == MaterialEnvironmentPath || std::ranges::binary_search(SourceRoots, Path);
			}
			std::vector<FShaderMacroDefinition> Macros;
		};
		FXxHash128 ContractHash{};
		FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
			EMaterialDomain Domain);
		FMaterialStaticProperties ShaderProperties;
		std::map<FMaterialShaderVariant, FEntry> Entries;
		std::set<FGuid> RequiredAttributes;
		// Required by the shading model even when its color pass is excluded.
		std::vector<FMaterialCustomOutputDefinition> RequiredCustomOutputs;
		std::set<std::string> SourceRoots;
		FShaderCompileOptions ManifestOptions;
	private:
		auto Select(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
			EMaterialDomain Domain) -> void;
	};
	namespace MIR { class FModule; }
	struct FLinkedMaterialEvaluation;
	auto GenerateMaterialShaderJob(const FMaterialShaderMap& Map, const FMaterialShaderMapLayout& Layout,
		const FMaterialShaderVariant& Variant, const FMaterialShaderMapLayout::FEntry& Resolved,
		std::span<const FShaderParameterField> Fields, FXxHash128 Signature,
		const MIR::FModule& IR, const FLinkedMaterialEvaluation& Evaluation)
		-> std::expected<FGeneratedShaderCompileRequest, std::string>;

	auto AcquireMaterialShaderMapLayout(const FMaterialStaticProperties& Properties,
		const FMaterialShaderSelectionContext& Context, EMaterialDomain Domain) -> std::shared_ptr<const FMaterialShaderMapLayout>;
	auto ClearMaterialShaderMapLayouts() -> void;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialManifestOptions(FShaderTargetIdentity Target) -> FShaderCompileOptions;
}
#endif
