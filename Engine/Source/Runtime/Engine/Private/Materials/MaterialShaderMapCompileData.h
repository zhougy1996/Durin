#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "MaterialShaderSelection.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderParameterSchema.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	struct FMaterialShaderMapLayout;
	struct FMaterialShaderMapInputs;
	struct FLinkedMaterialEvaluation;
	namespace MIR { class FModule; struct FBuildResult; }

	// Retained through job completion. The graph and evaluation are translation scratch.
	struct FMaterialShaderMapCompileData
	{
		FMaterialCompilationOutput Output;
		struct FStage
		{
			FMaterialShaderRecord Shader;
			std::vector<uint16> ResourceIndices;
			std::vector<FGuid> CollectionIDs;
		};
		std::vector<FStage> Stages;
		FUniformProgram UniformProgram;
		std::vector<FShaderParameterField> ResourceDeclarations;
		FShaderTargetIdentity Target;
		std::shared_ptr<const FMaterialShaderMapLayout> Layout;
		std::vector<FMaterialCompilerDependency> Dependencies;
	};

	auto TranslateMaterial(FMaterialShaderMapCompileData& Result, const MIR::FBuildResult& Graph,
		FMaterialShaderMapInputs&& Inputs) -> std::expected<std::vector<FGeneratedShaderCompileRequest>, std::string>;
	auto PrepareMaterialShaderJobs(FMaterialShaderMapCompileData& Translation,
		const MIR::FModule& IR, const FLinkedMaterialEvaluation& Evaluation)
		-> std::expected<std::vector<FGeneratedShaderCompileRequest>, std::string>;
	auto BindMaterialShaderOutput(FMaterialShaderMapCompileData& Translation, size_t Index,
		const FShaderCompilerOutput& Product) -> FShaderOperationResult;
}
#endif
