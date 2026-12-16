#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"

#include "Materials/MaterialCustomOutput.h"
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
			const FVertexFactoryType* Factory = nullptr;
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
		auto SelectDependencies(FMaterialCompilerEnvironment& Environment) const -> void;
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
	auto ValidateMaterialStageSequence(std::span<const FMaterialCompiledShader> Stages, const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult;
	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output,
		const FShaderTargetIdentity& Target, std::span<const FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderMapLayout* Selected) -> bool;
	auto BuildMaterialShaderMapId(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderMapLayoutPtr& Selection,
		std::optional<FShaderTargetIdentity> CookTarget = {}, FXxHash128* GraphKey = nullptr) -> std::expected<FMaterialShaderMapId, std::string>;
	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderMapLayoutPtr& Selection) -> FMaterialCompilerSnapshotResult;
	auto ValidateMaterialEvaluationDomain(const MIR::FModule& IR) -> std::expected<void, std::string>;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;

	struct FMaterialGraphCapture
	{
		ENGINE_API FMaterialGraphCapture(MIR::FGraphSnapshot&& Input, const FMaterialCompilerEnvironment& Environment,
			const FMaterialShaderMapLayout& Layout, std::weak_ptr<const FMaterialCachedExpressionData> Summary = {});
		auto MatchesExpressionData(const DMaterialInterface& Material) const -> bool;

		MIR::FGraphSnapshot Graph;
		FXxHash128 InputIdentity;
		std::weak_ptr<const FMaterialCachedExpressionData> ExpressionData;
	};
	auto FindMaterialUniformCollection(const DMaterialInterface& Material, FGuid Id, std::string_view AssetPath)
		-> DMaterialParameterCollection*;
	auto ResolveMaterialExpressionSources(const DMaterialInterface& Material, const FMaterialShaderMap& Map)
		-> std::vector<MIR::FSource>;
	auto FindCapturedMaterialInput(const DMaterialInterface& Material, FXxHash128 GraphKey) -> std::shared_ptr<const FMaterialGraphCapture>;

	// Node indices refer to the normalized module used to link the plan.
	struct FLinkedMaterialEntry
	{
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
		std::vector<uint32> VertexNodes;
		FLinkedMaterialEntry WholePixel;
		bool bVertexSuppliesSceneInstanceId = false;
		std::map<FMaterialShaderVariant, FLinkedMaterialEntry> Entries;
	};
	auto LinkMaterialEvaluation(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		const FMaterialShaderMapLayout* Selection) -> FLinkedMaterialEvaluation;

	// Immutable CPU analysis shared by source-only recompiles. No owner or shader bindings.
	struct FMaterialProgramTranslationData
	{
		MIR::FModule IR;
		FLinkedMaterialEvaluation Evaluation;
		FXxHash128 InputIdentity{};
		FXxHash128 ConfigurationIdentity{};
	};

	// Detached CPU product. Shader binaries and publication success exist only in the map.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		FMaterialShaderMapId Identity;
		std::string CompilerIdentity;
		FShaderTargetIdentity Target;
		uint32 PassContractVersion = MaterialProgramFormatVersion;
		FMaterialShaderMapLayoutPtr Selection;
		std::vector<FMaterialCompilerDependency> Dependencies;
		FXxHash128 MaterialIdentity{};
		std::vector<FMaterialCompiledShader> CompiledShaders;
		std::shared_ptr<const FMaterialProgramTranslationData> TranslationData;
		std::shared_ptr<const FMaterialTranslationSourceMap> SourceMap;
		float CompileTime = 0;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		FMaterialCompilerResourceLimits ResourceLimits;

		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok; }
	};

	ENGINE_API auto MakeMaterialShaderStageRequests(const FMaterialTranslatedProgram& Translation) -> std::vector<FGeneratedShaderCompileRequest>;
	struct FShaderCompileJob
	{
		FGeneratedShaderCompileRequest Request;
		// Owned by the in-flight translation until the job group has drained.
		FMaterialCompiledShader* MaterialStage = nullptr;
	};
	ENGINE_API auto PrepareMaterialShaderJobs(FMaterialTranslatedProgram& Translation,
		const FMaterialShaderMap* Previous) -> std::expected<std::vector<FShaderCompileJob>, std::string>;
	auto BuildMaterialConfigurationIdentity(const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> ActiveCollections,
		const FMaterialRenderLayout& Layout, const FMaterialShaderMapLayout& Selection) -> FXxHash128;
	auto HashMaterialIdentity(FByteView CanonicalIR, FXxHash128 Configuration) -> FXxHash128;
	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment)
		-> std::expected<void, std::string>;
	auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment, const FMaterialShaderMapLayout& Selection, FXxHash128* GraphKey = nullptr) -> FMaterialShaderMapId;

	auto ValidateMaterialCompileRequest(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment) -> std::string;
	auto PrepareMaterialProgram(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Reusable = nullptr, FMaterialShaderMapId AdmittedId = {}) -> FMaterialProgramPreparationResult;
	auto BuildMaterialCompilationOutput(const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
		const FLinkedMaterialEvaluation& Evaluation, const FMaterialShaderMapLayout& Shaders) -> FMaterialCompilationOutput;
}
