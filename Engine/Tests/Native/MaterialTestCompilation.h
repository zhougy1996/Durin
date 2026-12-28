#pragma once

#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "../../Source/Runtime/Engine/Private/Shader/ShaderCompilingManager.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialPreshader.h"
#include "../../Source/Runtime/Engine/Private/Materials/MaterialTranslation.h"
#include "../../Source/Runtime/Engine/Private/Materials/MaterialIRBuilder.h"

namespace Durin::Testing
{
	// Build each detached graph once. Append accepts malformed test inputs.
	// Add infers legal stages from preceding values without folding or sharing.
	struct FDetachedGraph
	{
		MIR::FModuleBuilder Module;
		MIR::FModuleRoots Roots;

		template<std::derived_from<MIR::FValue> T>
		auto Append(T Value) -> uint32
		{
			const auto& Stored = Module.Append(std::move(Value));
			return Module.GetValues().IndexOf(Stored).value();
		}

		template<std::derived_from<MIR::FValue> T>
		auto Add(T Value) -> uint32
		{
			std::vector<FMaterialValueSemantics> Inputs;
			for (const auto Index : Value.GetUses()) Inputs.push_back(Module.GetValues().at(Index).GetSemantics());
			const auto Result = ResolveMaterialProgramNodeSemantics(Value, Inputs);
			EXPECT_TRUE(Result.has_value()) << (Result ? "" : Result.error());
			if (Result) Value.LegalStages = Result->Stages;
			return Append(std::move(Value));
		}

		auto Freeze() -> MIR::FModule { return std::move(Module).Freeze(Roots); }
	};

	// Exercise the same request checks, registered selection and worker translation
	// as an authored material. A detached fixture without an owner starts a new material revision.
	inline auto SelectMaterialRequest(const MIR::FGraphSnapshot& Graph, FMaterialCompilerEnvironment& Environment)
		-> FMaterialShaderMapLayoutPtr
	{
		if (!Environment.BaseMaterialId.IsValid()) Environment.BaseMaterialId = FGuid::NewGuid();
		auto Selection = AcquireMaterialShaderMapLayout(Graph.StaticProperties, Environment.GetShaderSelection(), Graph.IR.GetDomain());
		Selection->SelectDependencies(Environment);
		return Selection;
	}

	inline auto TranslateMaterial(const MIR::FCompilerInput& Input) -> FMaterialTranslatedProgram
	{
		if (auto Error = ValidateMaterialCompileRequest(Input, Input.Environment); !Error.empty())
			return {.Diagnostics = {{.Message = std::move(Error)}}};
		auto Environment = Input.Environment;
		auto Selection = SelectMaterialRequest(Input, Environment);
		const auto Id = BuildAuthoredShaderMapId(Environment, *Selection);
		return MaterialBuildPrivate::TranslateValidatedMaterialGraph(Input, Environment, std::move(Selection), Id);
	}

	inline auto FindUniformOutput(const MIR::FCompilerInput& Input, EMaterialProperty Property)
		-> std::optional<FPreshaderRange>
	{
		const auto Translation = TranslateMaterial(Input);
		if (!Translation)
		{
			ADD_FAILURE() << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
			return {};
		}
		const auto& Root = Translation.IR.GetAttribute(Property);
		if (!Root.bExpression) return {};
		return Translation.Evaluation.Outputs.at(Root.ExpressionIndex);
	}

	inline auto InspectMaterialSource(const FMaterialTranslatedProgram& Translation) -> FMaterialSourceGenerationResult
	{
		if (!Translation) return {.Diagnostics = Translation.Diagnostics};
		return GenerateWholeMaterialSlang(Translation);
	}

	inline auto InspectStageRequests(FMaterialTranslatedProgram Translation) -> std::vector<FGeneratedShaderCompileRequest>
	{
		if (!Translation)
		{
			ADD_FAILURE() << FormatMaterialProgramDiagnostics(Translation.Diagnostics);
			return {};
		}
		auto Jobs = PrepareMaterialShaderJobs(Translation);
		if (!Jobs)
		{
			ADD_FAILURE() << Jobs.error();
			return {};
		}
		return std::move(*Jobs);
	}

	inline auto BeginCompileMaterial(MIR::FCompilerInput Input, std::vector<FMaterialProgramDiagnostic>* Diagnostics = nullptr)
		-> std::shared_ptr<FMaterialResource>
	{
		if (auto Error = ValidateMaterialCompileRequest(Input, Input.Environment); !Error.empty())
		{
			if (Diagnostics) *Diagnostics = {{.Message = std::move(Error)}};
			return {};
		}
		auto Selection = SelectMaterialRequest(Input, Input.Environment);
		const auto Id = BuildAuthoredShaderMapId(Input.Environment, *Selection);
		return FShaderCompilingManager::BeginMaterialCook(std::move(Input), Id, std::move(Selection));
	}

	inline auto CompileMaterial(const MIR::FCompilerInput& Input, std::vector<FMaterialProgramDiagnostic>* Diagnostics = nullptr)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		auto Resource = BeginCompileMaterial(Input, Diagnostics);
		if (!Resource) return {};
		Resource->FinishCompilation();
		if (Diagnostics)
		{
			const auto& Errors = Resource->GetResourceDiagnostics();
			Diagnostics->assign(Errors.begin(), Errors.end());
		}
		return Resource->GetGameThreadShaderMap();
	}
}
