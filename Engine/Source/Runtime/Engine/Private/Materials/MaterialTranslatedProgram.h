#pragma once

#include "CoreMinimal.h"
#include "Shader/ShaderParameterSchema.h"

#include "Materials/MaterialCustomOutput.h"
#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	class FVertexFactoryType;
	struct FMaterialShaderEntryDescriptor;
	struct FMaterialCompilationConfiguration;
	struct FMaterialCachedExpressionData;
	class DMaterialParameterCollection;
	struct FMaterialEntryRootSelection
	{
		std::vector<FGuid> Attributes;
		std::vector<FGuid> CustomOutputs;
		auto GetRequiredIDs() const -> std::vector<FGuid>;
	};
	auto ResolveMaterialEntryRoots(const FMaterialShaderEntryDescriptor& Entry,
		const FMaterialStaticProperties& Properties) -> FMaterialEntryRootSelection;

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
			// Shader types and their registered descriptors have process lifetime.
			const FMaterialShaderEntryDescriptor* Descriptor = nullptr;
			FMaterialEntryRootSelection Roots;
			std::vector<std::string> SourceRoots;
			auto UsesSource(std::string_view Path) const -> bool
			{
				return Path == MaterialEnvironmentPath || std::ranges::binary_search(SourceRoots, Path);
			}
			std::vector<FShaderMacroDefinition> Macros;
		};
		// A code variant can feed several factory-specific shader instances.
		using FMeshPartitions = std::map<FMaterialShaderVariant, std::vector<const FVertexFactoryType*>>;
		FMeshPartitions MeshPartitions;
		static auto BuildMeshPartitions(const FMaterialShaderEntrySet& Variants, const FMaterialStaticProperties& Properties,
			const FMaterialCompilerEnvironment& Environment) -> FMeshPartitions;
		auto GetVariants() const -> const FMaterialShaderEntrySet& { return Variants; }
		ENGINE_API auto SelectDependencies(FMaterialCompilerEnvironment& Environment) const -> void;
		FXxHash128 ContractHash{};
		FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
			EMaterialDomain Domain);
		FMaterialStaticProperties ShaderProperties;
		std::map<FMaterialShaderVariant, FEntry> Entries;
		FMaterialGraphRoots GraphRoots;
		std::set<std::string> SourceRoots;
		FShaderCompileOptions ManifestOptions;
	private:
		auto Select(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
			EMaterialDomain Domain) -> void;
		FMaterialShaderEntrySet Variants;
	};
	using FMaterialShaderMapLayoutPtr = std::shared_ptr<const FMaterialShaderMapLayout>;
	auto ClearMaterialShaderMapLayouts() -> void;
	ENGINE_API auto AcquireMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Env,
		EMaterialDomain Domain) -> FMaterialShaderMapLayoutPtr;
	// Generated uniforms and the registered pass and factory declarations compose here.
	struct FMaterialParameterSchema
	{
		FXxHash128 Identity{};
		std::vector<FShaderParameterField> Fields;
	};

	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FMaterialParameterSchema& Schema,
		EShaderFrequency Frequency)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	auto BuildMaterialShaderMapId(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderMapLayoutPtr& Selection,
		std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<FMaterialShaderMapId, std::string>;
	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderMapLayoutPtr& Selection) -> FMaterialCompilerSnapshotResult;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;

	struct FMaterialGraphCapture
	{
		FMaterialGraphCapture(MIR::FGraphSnapshot&& Input, std::weak_ptr<const FMaterialCachedExpressionData> Summary = {});
		auto MatchesExpressionData(const DMaterialInterface& Material) const -> bool;

		MIR::FGraphSnapshot Graph;
		std::weak_ptr<const FMaterialCachedExpressionData> ExpressionData;
	};
	auto FindMaterialUniformCollection(const DMaterialInterface& Material, FGuid Id, std::string_view AssetPath)
		-> DMaterialParameterCollection*;

	// Dependency order refers directly to the captured module. Only demanded roots are present.
	struct FLinkedMaterialEntry
	{
		bool bVertex = false;
		std::vector<uint32> Nodes;
		std::vector<MIR::FModule::FAttributeRoot> AttributeRoots;
		std::vector<MIR::FModule::FAttributeRoot> CustomOutputRoots;
		FMaterialEntryRequirements Requirements;
	};
	struct FLinkedMaterialEvaluation
	{
		EMaterialDomain Domain = EMaterialDomain::Surface;
		FMaterialProgramRequirements ModuleRequirements;
		struct FInterpolator
		{
			uint32 ReadNode;
			uint32 VertexValue;
			FMaterialValueSemantics Semantics;
		};
		// Positions in this vector define the shared varying slots.
		std::vector<FInterpolator> Interpolators;
		std::array<std::array<bool, 8>, 2> CustomDataSlots{};
		// LiveNodes retains the validated MIR closure. Entry orders stop at CPU outputs.
		std::vector<uint32> LiveNodes;
		std::vector<std::optional<FPreshaderRange>> Outputs;
		std::vector<uint32> VertexNodes;
		FLinkedMaterialEntry WholePixel;
		bool bVertexSuppliesSceneInstanceId = false;
		std::map<FMaterialShaderVariant, FLinkedMaterialEntry> Entries;
	};
	auto AnalyzeMaterialEvaluation(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection)
		-> std::expected<FLinkedMaterialEvaluation, std::string>;

	auto CompileMaterialPreshader(const MIR::FModule& IR, FLinkedMaterialEvaluation& Evaluation,
		std::span<const FMaterialCompilerParameterDeclaration> Inputs, const FMaterialCompilerResourceLimits& Limits)
		-> FUniformProgramResult;

	struct FMaterialParameterSchemas
	{
		FMaterialParameterSchema Base;
		std::map<std::string, FMaterialParameterSchema, std::less<>> ByType;

		auto FindOrBuild(const std::string& Type, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
			-> std::expected<const FMaterialParameterSchema*, std::string>;
	};

	// Detached CPU product. Shader binaries and publication success exist only in the map.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		FUniformProgram UniformProgram;
		FMaterialParameterSchemas ParameterSchemas;
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		FMaterialShaderMapId Identity;
		std::string CompilerIdentity;
		FShaderTargetIdentity Target;
		uint32 PassContractVersion = MaterialPassContractVersion;
		FMaterialShaderMapLayoutPtr Selection;
		std::vector<FMaterialCompilerDependency> Dependencies;
		MIR::FModule IR;
		FLinkedMaterialEvaluation Evaluation;
		float CompileTime = 0;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		FMaterialCompilerResourceLimits ResourceLimits;

		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok && UniformProgram; }
	};

	ENGINE_API auto GenerateWholeMaterialSlang(const FMaterialTranslatedProgram& Translation) -> FMaterialSourceGenerationResult;
	ENGINE_API auto PrepareMaterialShaderJobs(const FMaterialTranslatedProgram& Translation)
		-> std::expected<std::vector<FGeneratedShaderCompileRequest>, std::string>;
	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment)
		-> std::expected<void, std::string>;
	ENGINE_API auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment, const FMaterialShaderMapLayout& Selection) -> FMaterialShaderMapId;

	ENGINE_API auto ValidateMaterialCompileRequest(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment) -> std::string;
	struct FMaterialProgramPreparationResult
	{
		bool bSucceeded = false;
		FLinkedMaterialEvaluation Evaluation;
		FUniformProgram Uniforms;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;

		explicit operator bool() const { return bSucceeded; }
	};

	auto PrepareMaterialProgram(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection) -> FMaterialProgramPreparationResult;
	auto FinalizeMaterialCompilationOutput(FMaterialTranslatedProgram& Output, std::span<FMaterialCompiledShader> Stages,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> bool;
	auto BuildMaterialCompilationOutput(FMaterialTranslatedProgram& Result, FUniformProgram Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment) -> FShaderOperationResult;
}
