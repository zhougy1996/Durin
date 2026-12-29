#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "RHIDefinitions.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderParameterSchema.h"
#include "Shader/ShaderCompilerCore.h"

#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderSelection.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	class FVertexFactoryType;
	struct FMaterialShaderEntryDescriptor;
	struct FMaterialCompilationConfiguration;
	struct FMaterialCachedExpressionData;
	class DMaterialParameterCollection;
	struct FMaterialGraphRoots
	{
		std::set<FGuid> Attributes;
		// Required by the shading model even when its color pass is excluded.
		std::vector<FMaterialCustomOutputDefinition> RequiredCustomOutputs;
	};

	inline constexpr std::string_view MaterialEnvironmentPath = "/Engine/MaterialCompilerEnvironment";
	struct FMaterialShaderMapLayout
	{
		struct FEntry
		{
			FMaterialShaderEntryDescriptor Descriptor;
			FMaterialEntryRootSelection Roots;
			std::vector<std::string> SourceRoots;
			auto UsesSource(std::string_view Path) const -> bool
			{
				return Path == MaterialEnvironmentPath || std::ranges::binary_search(SourceRoots, Path);
			}
			std::vector<FShaderMacroDefinition> Macros;
		};
		auto GetVariants() const -> const FMaterialShaderEntrySet& { return Variants; }
		FXxHash128 ContractHash{};
		FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
			EMaterialDomain Domain);
		FMaterialStaticProperties ShaderProperties;
		std::map<FMaterialShaderVariant, FEntry> Entries;
		FMaterialGraphRoots GraphRoots;
		std::set<std::string> SourceRoots;
		FShaderCompileOptions ManifestOptions;
	private:
		auto Select(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
			EMaterialDomain Domain) -> void;
		FMaterialShaderEntrySet Variants;
	};
	using FMaterialShaderMapLayoutPtr = std::shared_ptr<const FMaterialShaderMapLayout>;
	auto ClearMaterialShaderMapLayouts() -> void;
	auto BuildMaterialShaderMapId(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderMapLayoutPtr& Selection,
		std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<FMaterialShaderMapId, std::string>;
	auto CaptureMaterialGraph(const DMaterialInterface& Material, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection)
		-> std::expected<MIR::FGraphSnapshot, std::vector<FMaterialProgramDiagnostic>>;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
}
#endif
