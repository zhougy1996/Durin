#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "MaterialShaderMapLayout.h"
#include "Materials/MaterialPreshader.h"

namespace Durin
{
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
		bool bVertexSuppliesSceneInstanceId = false;
		std::map<FMaterialShaderVariant, FLinkedMaterialEntry> Entries;
	};
	auto AnalyzeMaterialEvaluation(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection)
		-> std::expected<FLinkedMaterialEvaluation, std::string>;

	auto CompileMaterialPreshader(const MIR::FModule& IR, FLinkedMaterialEvaluation& Evaluation,
		std::span<const FMaterialCompilerParameterDeclaration> Inputs, const FMaterialResourceLimits& Limits)
		-> FUniformProgramResult;

	// Detached CPU product. Shader binaries and publication success exist only in the map.
	struct FMaterialTranslatedProgram : FMaterialCompilationOutput
	{
		FUniformProgram UniformProgram;
		std::vector<FShaderParameterField> ResourceDeclarations;
		FShaderTargetIdentity Target;
		FMaterialShaderMapLayoutPtr Selection;
		std::vector<FMaterialCompilerDependency> Dependencies;
		MIR::FModule IR;
		FLinkedMaterialEvaluation Evaluation;
		float CompileTime = 0;
	};

	auto PrepareMaterialShaderJobs(FMaterialTranslatedProgram& Translation)
		-> std::expected<std::vector<FGeneratedShaderCompileRequest>, std::string>;
	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment)
		-> std::expected<void, std::string>;
	struct FPreparedMaterialProgram
	{
		FLinkedMaterialEvaluation Evaluation;
		FUniformProgram Uniforms;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
	};

	auto PrepareMaterialProgram(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection) -> std::expected<FPreparedMaterialProgram, std::string>;
	auto FinalizeMaterialCompilationOutput(FMaterialTranslatedProgram& Output, std::span<const FShaderCode> Stages,
		std::span<const FShaderCompilerOutput> Products,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> bool;
	auto BuildMaterialCompilationOutput(FMaterialTranslatedProgram& Result, FUniformProgram Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment) -> FShaderOperationResult;
}
#endif
