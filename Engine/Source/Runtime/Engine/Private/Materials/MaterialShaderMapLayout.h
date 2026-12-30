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
	class DMaterial;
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
	};
	using FMaterialShaderMapLayoutPtr = std::shared_ptr<const FMaterialShaderMapLayout>;
	auto ClearMaterialShaderMapLayouts() -> void;
	struct FMaterialShaderMapInputs
	{
		FMaterialShaderMapId Id;
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderMapLayoutPtr Layout;
	};
	auto ResolveMaterialShaderMapInputs(const DMaterialInterface& Material, const FMaterialCompilationConfiguration& Configuration,
		std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<FMaterialShaderMapInputs, std::string>;
	auto BuildMaterialGraph(const DMaterial& Owner, const FMaterialCompilerEnvironment& Environment,
		const FMaterialGraphRoots* Demanded) -> MIR::FBuildResult;
	auto ResolveMaterialCollection(const DMaterialInterface& Material, const FMaterialParameterCollectionLayout& Schema)
		-> std::expected<FMaterialParameterCollectionLayout, std::string>;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialManifestOptions(FShaderTargetIdentity Target) -> FShaderCompileOptions;
}
#endif
