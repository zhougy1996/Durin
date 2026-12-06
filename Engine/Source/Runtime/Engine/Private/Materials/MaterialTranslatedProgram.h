#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCompileRequestKey.h"

#include "Materials/MaterialCustomOutput.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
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

	struct FResolvedMaterialShaders
	{
		struct FEntry
		{
			FMaterialEntryRootSelection Roots;
			std::vector<std::string> SourceRoots;
			std::vector<size_t> SourceTrees;
			std::vector<FShaderMacroDefinition> Macros;
		};
		FMaterialShaderEntrySet Names;
		std::map<FMaterialShaderVariant, FEntry> Entries;
		FMaterialGraphRoots GraphRoots;
		std::vector<FMaterialCompilerDependency> Dependencies;
		// Indices into Dependencies, in canonical path order.
		std::vector<size_t> ExplicitDependencies, SourceTrees;
		FByteBuffer Contract;
		FShaderCompileOptions ManifestOptions;
	};
	using FMaterialShaderSelection = std::shared_ptr<const FResolvedMaterialShaders>;
	auto ResolveMaterialShaders(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Env,
		EMaterialDomain Domain) -> FMaterialShaderSelection;
	auto ValidateMaterialStageSequence(std::span<const FMaterialCompiledShader> Stages, const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult;
	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output, FMaterialShaderMapId Identity,
		std::string_view Target, std::span<const FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderEntrySet* Selected) -> bool;
	auto BuildMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderSelection& Selection,
		std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<void, std::string>;
	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderSelection& Selection) -> FMaterialCompilerSnapshotResult;
	inline constexpr std::string_view MaterialEnvironmentPath = "/Engine/MaterialCompilerEnvironment";
	auto ValidateMaterialEvaluationDomain(const MIR::FModule& IR) -> std::expected<void, std::string>;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;

	struct FMaterialCachedCompilerInput
	{
		std::weak_ptr<const FMaterialCachedExpressionData> ExpressionData;
		auto MatchesExpressionData(const DMaterialInterface& Material) const -> bool;
		std::shared_ptr<const MIR::FCompilerInput> Input;
		FXxHash128 InputIdentity{};
	};
	auto FindMaterialUniformCollection(const DMaterialInterface& Material, FGuid Id, std::string_view AssetPath)
		-> DMaterialParameterCollection*;
	auto ResolveMaterialExpressionSources(const DMaterialInterface& Material, const FMaterialShaderMap& Map)
		-> std::vector<MIR::FSource>;
	auto FindCapturedMaterialInput(const DMaterialInterface& Material, FMaterialShaderMapId Id) -> std::shared_ptr<const FMaterialCachedCompilerInput>;
	auto CaptureMaterialCompilerInput(const DMaterialInterface& Material, FMaterialShaderMapId Id,
		FMaterialCompilerEnvironment Environment, FMaterialShaderSelection& Selection,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> std::shared_ptr<const FMaterialCachedCompilerInput>;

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
		const FResolvedMaterialShaders& Selection, bool bLinkWholeMaterial = false) -> FLinkedMaterialEvaluation;

	// Detached CPU product. Shader binaries and publication success exist only
	// in FMaterialShaderMap, constructed by final assembly.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		FMaterialShaderMapId Identity;
		std::string CompilerIdentity;
		std::string Target;
		uint32 PassContractVersion = MaterialProgramFormatVersion;
		FMaterialShaderEntrySet RequiredEntries;
		FLinkedMaterialEvaluation Evaluation;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		FMaterialShaderSelection Selection;
		FXxHash128 MaterialIdentity{};
		std::vector<FMaterialCompiledShader> CompiledShaders;
		std::shared_ptr<const FMaterialProgramTranslationData> TranslationData;
		std::shared_ptr<const FMaterialTranslationSourceMap> SourceMap;
		float CompileTime = 0;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		FMaterialCompilerResourceLimits ResourceLimits;

		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok; }
	};

	auto GeneratePreparedMaterialProgram(const MIR::FCompilerInput& Input, FMaterialProgramPreparationResult&& Prepared,
		FMaterialTranslatedProgram& Result, FXxHash128 InputIdentity) -> void;
	ENGINE_API auto MakeMaterialShaderStageRequests(const FMaterialTranslatedProgram& Translation) -> std::vector<FGeneratedShaderCompileRequest>;
	struct FShaderCompileJob
	{
		FGeneratedShaderCompileRequest Request;
		// Owned by the in-flight translation until the job group has drained.
		FMaterialCompiledShader* MaterialStage = nullptr;
	};
	ENGINE_API auto PrepareMaterialShaderJobs(FMaterialTranslatedProgram& Translation,
		const FMaterialShaderMap* Previous) -> std::expected<std::vector<FShaderCompileJob>, std::string>;
	auto BuildMaterialConfigurationIdentity(const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> ActiveCollections,
		const FMaterialRenderLayout& Layout, const FResolvedMaterialShaders& Selection) -> FXxHash128;
	auto HashMaterialIdentity(FByteView CanonicalIR, FXxHash128 Configuration) -> FXxHash128;
	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment, FMaterialShaderSelection* Selection = nullptr)
		-> std::expected<void, std::string>;
	auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment, const FMaterialStaticProperties& Properties, const FResolvedMaterialShaders& Selection) -> FMaterialShaderMapId;
	auto ResolveMaterialShaderMapIdentity(const FMaterialCompilerEnvironment& Environment, const FMaterialStaticProperties& Properties,
		FXxHash128 MaterialIdentity, const FResolvedMaterialShaders& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Previous = nullptr) -> FMaterialShaderMapId;
	ENGINE_API auto MakeMaterialShaderCompileRequest(const FMaterialTranslatedProgram& Translation) -> FGeneratedShaderCompileRequest;

	namespace MaterialBuildPrivate
	{
		auto FindRetainedShaderMapForRequest(FMaterialCompileRequestKey RequestKey, const MIR::FCompilerInput& Input,
			std::vector<FMaterialTranslationSourceIndex>& SourceIndices) -> std::shared_ptr<const FMaterialShaderMap>;
		auto RecordShaderMapRequest(FMaterialCompileRequestKey RequestKey, const FMaterialShaderMap& Map,
			const std::vector<FMaterialTranslationSourceIndex>& SourceIndices) -> void;
	}
	auto ValidateMaterialCompileRequest(const MIR::FCompilerInput& Input) -> std::string;
	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input, const FResolvedMaterialShaders& Selection,
		std::vector<FMaterialCompiledShader>* Stages) -> FMaterialProgramPreparationResult;
	auto BuildMaterialCompilationOutput(const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialShaderMapId Identity,
		const FLinkedMaterialEvaluation& Evaluation) -> FMaterialCompilationOutput;
}
