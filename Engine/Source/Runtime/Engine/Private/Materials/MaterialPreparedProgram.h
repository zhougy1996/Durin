#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialProgramCompiler.h"

namespace Durin
{
	auto GetMaterialCompilationProperties(EMaterialDomain Domain, const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment) -> std::set<EMaterialProperty>;
	auto ValidateMaterialStageSequence(std::span<const FShaderCode> Stages, const FMaterialRenderLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits, const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult;
	auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
		-> std::expected<std::vector<FMaterialShaderBinding>, std::string>;
	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output, FMaterialProgramIdentity Identity,
		std::string_view Target, std::span<const FShaderCode> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> bool;
	auto BuildMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		FMaterialCookConfiguration Configuration, std::optional<FShaderTargetIdentity> CookTarget = {}) -> std::expected<void, std::string>;
	auto SelectMaterialCompilerDependencies(const FMaterialCompilerEnvironment& Environment,
		const FMaterialStaticProperties& Properties, EMaterialDomain Domain) -> std::vector<FMaterialCompilerDependency>;
	auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor* Entry = nullptr) -> std::vector<std::string>;
	auto ValidateMaterialEvaluationDomain(const MIR::FModule& IR) -> std::expected<void, std::string>;
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions;

	struct FMaterialTranslationInput
	{
		FSharedByteBuffer Bytes;
		FXxHash128 Identity;
	};

	// Captured together, then shared as const by submission and compilation.
	struct FMaterialPreparedProgram
	{
		MIR::FNormalizationResult Normalized;
		FMaterialStaticProperties StaticProperties;
		FMaterialCompilerEnvironment Environment;
	};

	// Detached CPU product. Shader binaries and publication success exist only
	// in FMaterialShaderMap, constructed by final assembly.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		FMaterialProgramIdentity Identity;
		std::string CompilerIdentity;
		std::string Target;
		uint32 PassContractVersion = CurrentMaterialPassContractVersion;
		FMaterialShaderEntrySet RequiredEntries = GetDefaultMaterialShaderEntries();
		std::vector<FMaterialCompilerEnvironment::FStaticBoolValue> StaticBools;
		MIR::FModule IR;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		std::string GeneratedSource;
		std::vector<FMaterialCompilerDependency> Dependencies;
		float CompileTime = 0;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		FMaterialCompilerResourceLimits ResourceLimits;
		std::vector<FMaterialTranslationSource> Sources;

		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok; }
	};

	ENGINE_API auto TranslatePreparedMaterialProgram(const FMaterialPreparedProgram& Input)
		-> FMaterialTranslatedProgram;
	ENGINE_API auto MakeMaterialShaderStageRequests(const FMaterialTranslatedProgram& Translation,
		bool bForceRecompile) -> std::vector<FGeneratedShaderCompileRequest>;
	auto BuildMaterialProgramRequirements(const MIR::FModule& IR) -> FMaterialProgramRequirements;
	ENGINE_API auto MakeMaterialShaderCompileRequest(const FMaterialTranslatedProgram& Translation,
		bool bForceRecompile) -> FGeneratedShaderCompileRequest;

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input) -> FMaterialPreparedProgram;
	namespace MaterialBuildPrivate
	{
		auto FindShaderMapIdForRequest(FMaterialProgramIdentity RequestId, const MIR::FCompilerInput& Input,
			std::vector<FMaterialTranslationSource>& Sources) -> FMaterialProgramIdentity;
		auto RecordShaderMapRequest(FMaterialProgramIdentity RequestId, const FMaterialShaderMap& Map,
			std::span<const FMaterialTranslationSource> Sources) -> void;
	}
	auto ValidateMaterialCompileRequest(const MIR::FCompilerInput& Input) -> std::string;
	auto AppendMaterialShaderDependencies(FByteBuffer& Bytes, const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void;
	auto ValidateMaterialNormalizationEnvironment(const MIR::FCompilerInput& Input) -> MIR::FNormalizationResult;
}
