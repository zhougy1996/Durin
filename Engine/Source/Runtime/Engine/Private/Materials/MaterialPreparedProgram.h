#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCompileRequestKey.h"

#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	struct FMaterialCachedExpressionData;
	class DMaterialParameterCollection;
	struct FResolvedMaterialShaders
	{
		struct FEntry
		{
			std::vector<std::string> SourceRoots;
			std::vector<size_t> SourceTrees;
			std::vector<FShaderMacroDefinition> Macros;
		};
		FMaterialShaderEntrySet Names;
		std::map<std::string, FEntry, std::less<>> Entries;
		std::vector<FMaterialCompilerDependency> Dependencies;
		// Indices into Dependencies, in canonical path order.
		std::vector<size_t> ExplicitDependencies, SourceTrees;
		FByteBuffer Contract;
		FShaderCompileOptions ManifestOptions;
	};
	using FMaterialShaderSelection = std::shared_ptr<const FResolvedMaterialShaders>;
	auto ResolveMaterialShaders(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Env,
		EMaterialDomain Domain) -> FMaterialShaderSelection;
	auto GetMaterialCompilationProperties(const FMaterialStaticProperties& Properties, const FMaterialShaderEntrySet& Entries) -> std::set<EMaterialProperty>;
	auto ValidateMaterialStageSequence(std::span<const FMaterialCompiledShader> Stages, const FMaterialRenderLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits, const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult;
	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output, FMaterialShaderMapId Identity,
		std::string_view Target, std::span<const FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderEntrySet* Selected) -> bool;
	auto BuildMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		FMaterialCookConfiguration Configuration, std::optional<FShaderTargetIdentity> CookTarget, FMaterialShaderSelection& Selection) -> std::expected<void, std::string>;
	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderSelection& Selection) -> FMaterialCompilerSnapshotResult;
	inline constexpr std::string_view MaterialEnvironmentPath = "/Engine/MaterialCompilerEnvironment";
	auto ValidateMaterialEvaluationDomain(const MIR::FModule& IR) -> std::expected<void, std::string>;
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;

	struct FMaterialTranslationInput
	{
		FSharedByteBuffer Bytes;
		FXxHash128 Identity;
	};

	struct FMaterialCachedCompilerInput
	{
		std::weak_ptr<const FMaterialCachedExpressionData> ExpressionData;
		auto MatchesExpressionData(const DMaterialInterface& Material) const -> bool;
		std::shared_ptr<const MIR::FCompilerInput> Input;
		std::shared_ptr<const FMaterialTranslationInput> Encoded;
	};
	auto FindMaterialUniformCollection(const DMaterialInterface& Material, FGuid Id) -> DMaterialParameterCollection*;
	auto ResolveMaterialExpressionSources(const DMaterialInterface& Material, FMaterialShaderMapId Id,
		const FMaterialTranslationIdentity& Translation, const FMaterialCompilerEnvironment& Environment, FMaterialShaderSelection& Selection)
		-> std::vector<MIR::FSource>;
	auto FindCapturedMaterialInput(const DMaterialInterface& Material, FMaterialShaderMapId Id) -> std::shared_ptr<const FMaterialCachedCompilerInput>;
	auto CaptureMaterialCompilerInput(const DMaterialInterface& Material, FMaterialShaderMapId Id,
		FMaterialCompilerEnvironment Environment, FMaterialShaderSelection& Selection,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> std::shared_ptr<const FMaterialCachedCompilerInput>;

	// Captured together, then shared as const by submission and compilation.
	struct FMaterialPreparedProgram
	{
		MIR::FNormalizationResult Normalized;
		FMaterialStaticProperties StaticProperties;
		FMaterialCompilerEnvironment Environment;
		FMaterialShaderSelection Selection;
	};

	// Indices refer to the immutable normalized module. Pixel order follows its
	// topological numbering; vertex order follows WPO and then varying slots.
	struct FMaterialPixelClosure
	{
		std::vector<uint32> Nodes;
		FMaterialProgramRequirements Context;
	};
	struct FMaterialEntryAnalysis
	{
		std::vector<uint32> Interpolators;
		std::array<std::array<bool, 8>, 2> CustomDataSlots{};
		std::vector<uint32> VertexNodes;
		FMaterialPixelClosure AllPixel;
		bool bVertexSuppliesSceneInstanceId = false;
		struct FEntry
		{
			std::vector<FGuid> AttributeIDs;
			FMaterialPixelClosure Pixel;
		};
		std::map<std::string, FEntry, std::less<>> Entries;
	};
	auto AnalyzeMaterialEntries(const MIR::FModule& IR, const FMaterialStaticProperties& Properties,
		const FMaterialShaderEntrySet& Selected) -> FMaterialEntryAnalysis;

	// Detached CPU product. Shader binaries and publication success exist only
	// in FMaterialShaderMap, constructed by final assembly.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		FMaterialShaderMapId Identity;
		std::string CompilerIdentity;
		std::string Target;
		uint32 PassContractVersion = CurrentMaterialPassContractVersion;
		FMaterialShaderEntrySet RequiredEntries;
		std::vector<FMaterialCompilerEnvironment::FStaticBoolValue> StaticBools;
		MIR::FModule IR;
		FMaterialEntryAnalysis Analysis;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		std::string GeneratedSource;
		FMaterialShaderSelection Selection;
		FXxHash128 MaterialIdentity{};
		std::vector<FMaterialCompiledShader> CompiledShaders;
		FMaterialTranslationIdentity TranslationIdentity;
		std::shared_ptr<const FMaterialProgramDebugData> RetainedTranslation;
		auto GetIR() const -> const MIR::FModule& { return RetainedTranslation ? RetainedTranslation->IR : IR; }
		float CompileTime = 0;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		FMaterialCompilerResourceLimits ResourceLimits;
		std::vector<FMaterialTranslationSource> Sources;

		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok; }
	};

	ENGINE_API auto TranslatePreparedMaterialProgram(const FMaterialPreparedProgram& Input)
		-> FMaterialTranslatedProgram;
	ENGINE_API auto MakeMaterialShaderStageRequests(const FMaterialTranslatedProgram& Translation) -> std::vector<FGeneratedShaderCompileRequest>;
	struct FShaderCompileJob
	{
		FGeneratedShaderCompileRequest Request;
		// Owned by the in-flight translation until the job group has drained.
		FMaterialCompiledShader* MaterialStage = nullptr;
	};
	auto PrepareMaterialShaderJobs(FMaterialTranslatedProgram& Translation,
		const FMaterialShaderMap* Previous) -> std::expected<std::vector<FShaderCompileJob>, std::string>;
	auto BuildMaterialProgramRequirements(const MIR::FModule& IR) -> FMaterialProgramRequirements;
	auto BuildMaterialConfigurationIdentity(const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> ActiveCollections,
		const FMaterialRenderLayout& Layout, const FResolvedMaterialShaders& Selection) -> FXxHash128;
	auto HashMaterialIdentity(FByteView CanonicalIR, FXxHash128 Configuration) -> FXxHash128;
	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment, FMaterialShaderSelection* Selection = nullptr)
		-> std::expected<void, std::string>;
	auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment, const FMaterialStaticProperties& Properties, const FResolvedMaterialShaders& Selection) -> FMaterialShaderMapId;
	auto BuildMaterialShaderMapIdentity(FXxHash128 MaterialIdentity, const FResolvedMaterialShaders& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Previous = nullptr) -> FMaterialShaderMapId;
	ENGINE_API auto MakeMaterialShaderCompileRequest(const FMaterialTranslatedProgram& Translation) -> FGeneratedShaderCompileRequest;

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input, FMaterialShaderSelection Selection) -> FMaterialPreparedProgram;
	namespace MaterialBuildPrivate
	{
		auto FindRetainedShaderMapForRequest(FMaterialCompileRequestKey RequestKey, const MIR::FCompilerInput& Input,
			std::vector<FMaterialTranslationSource>& Sources) -> std::shared_ptr<const FMaterialShaderMap>;
		auto RecordShaderMapRequest(FMaterialCompileRequestKey RequestKey, const FMaterialShaderMap& Map,
			std::span<const FMaterialTranslationSource> Sources) -> void;
	}
	auto ValidateMaterialCompileRequest(const MIR::FCompilerInput& Input) -> std::string;
	namespace MIR { auto Normalize(const FCompilerInput& Input, const FResolvedMaterialShaders& Selection) -> FNormalizationResult; }
	auto BuildMaterialCompilationOutput(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialShaderMapId Identity,
		const FMaterialShaderEntrySet& Selected, const FMaterialEntryAnalysis& Analysis) -> FMaterialCompilationOutput;
	auto ValidateMaterialNormalizationEnvironment(const MIR::FCompilerInput& Input) -> MIR::FNormalizationResult;
}
