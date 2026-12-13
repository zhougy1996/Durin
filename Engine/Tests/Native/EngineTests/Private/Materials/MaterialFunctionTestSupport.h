#include "FunctionPortTestFixture.h"
#include "DObject/Package.h"
#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionInputs.h"

#include "TypedMaterialGraphTestFixture.h"
#include "MaterialTestSupport.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "StandardMaterialFunctionTestFixture.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Asset/Testing.h"
#include "Asset/References.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Cook.h"
#include "AssetTools/IAssetTools.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeTestSupport.h"
#include "MaterialFunctionPreview.h"
#include "MaterialEditorModule.h"
#include "FMaterialEditor.h"
#include "MaterialFunctionEditingSession.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"

namespace Durin::MaterialEditor
{
	struct FMaterialFunctionEditorTestAccess
	{
		static auto& GetFunctionSession(FAssetEditorToolkit& Toolkit, std::string_view)
		{ return *static_cast<FMaterialEditor&>(Toolkit).GetFunctionSession(); }
	};
}

namespace
{
	template<class TOwner> auto GetFunctionCalls(const TOwner& Owner) -> std::vector<const Durin::DMaterialExpressionFunctionCall*>
	{
		std::vector<const Durin::DMaterialExpressionFunctionCall*> Calls;
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
			if (const auto* Call = Durin::Cast<Durin::DMaterialExpressionFunctionCall>(Expression.Get())) Calls.push_back(Call);
		return Calls;
	}

	struct FFunctionTestExpressions
	{
		Durin::FMaterialFunctionSignature Signature;
		std::vector<Durin::TStrongObjectPtr<Durin::DMaterialExpression>> Expressions;
		auto Pointers() const -> std::vector<Durin::DMaterialExpression*>
		{
			std::vector<Durin::DMaterialExpression*> Result;
			for (const auto& Expression : Expressions) Result.push_back(Expression.Get());
			return Result;
		}
		auto Validate() const -> Durin::FMaterialProgramValidationResult
		{ return Durin::MIR::FGraphBuilder::ValidateFunction(Durin::Testing::WithFunctionPorts(Signature, Pointers())); }
		auto Apply(Durin::DMaterialFunction& Function) const -> Durin::FMaterialProgramValidationResult
		{ return Function.SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Pointers())); }
	};
	auto CaptureFunctionExpressions(const Durin::DMaterialFunction& Function) -> FFunctionTestExpressions
	{
		FFunctionTestExpressions Graph;
		Graph.Signature = Function.GetFunctionSignature();
		for (const auto& Expression : Function.GetExpressionCollection().Expressions)
			Graph.Expressions.emplace_back(Durin::DuplicateObject(Expression.Get(), Durin::GetTransientPackage(), Durin::NAME_None).value());
		for (auto& Node : Graph.Expressions)
			Durin::VisitStoredMaterialInputs(*Node, [&](Durin::FMaterialExpressionInput& Input) {
				if (!Input.Expression) return;
				const auto It = std::ranges::find_if(Graph.Expressions, [&](const auto& E) { return E->Id == Input.GetExpressionId(); });
				if (It != Graph.Expressions.end()) Input.Expression = It->Get();
			});
		return Graph;
	}

	auto PublishRootFunction(Durin::DMaterial& Material, Durin::DMaterialFunction& Function,
		Durin::FGuid CallId) -> Durin::FMaterialProgramValidationResult
	{
		auto Call = Durin::Testing::MakeGraphExpression<Durin::DMaterialExpressionFunctionCall>(CallId);
		const auto& Output = Function.GetFunctionSignature().Outputs[0];
		Call->Function = &Function;
		Call->FunctionOutputs = {{Output.Id, Output.Type}};
		const std::array<Durin::DMaterialExpression*, 1> Expressions{Call.Get()};
		Durin::FMaterialRootInputs Outputs;
		Outputs.Attributes = {Call.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
		return Material.SetMaterialExpressions(Expressions, Outputs);
	}

	auto BuildTypedExpressions(std::span<Durin::DMaterialExpression* const> Expressions,
		const Durin::FMaterialRootInputs& Outputs) -> Durin::MIR::FBuildResult
	{
		Durin::MIR::FBuildEnvironment Environment;
		Environment.FindFunction = [](const Durin::DMaterialFunctionInterface& Function)
			-> std::optional<Durin::MIR::FFunctionBody> {
			if (const auto* Owner = Durin::Cast<Durin::DMaterialFunction>(&Function))
				return Owner->GetExpressionBody();
			return std::nullopt;
		};
		Durin::MIR::FGraphBuilder Context(Expressions, std::move(Environment));
		return Context.FinishSurface(Outputs);
	}

	auto PrepareTypedExpressions(std::span<Durin::DMaterialExpression* const> Expressions,
		const Durin::FMaterialRootInputs& Outputs) -> Durin::FMaterialProgramPreparationResult
	{
		auto Built = BuildTypedExpressions(Expressions, Outputs);
		if (!Built) return {.Diagnostics = std::move(Built.Diagnostics)};
		Durin::MIR::FCompilerInput Input;
		Input.IR = std::move(Built.IR);
		Input.Parameters = std::move(Built.Parameters);
		Input.Sources = std::move(Built.Sources);
		Input.Environment.CompilerIdentity = "TypedFunctionExpressionTest";
		return Durin::PrepareMaterialProgram(Input);
	}
}

namespace
{
	auto FunctionPort(uint32 Id, Durin::EMaterialProgramValueType Type, std::string Name)
		-> Durin::FMaterialFunctionPort
	{
		return {.Id = {0xa04759c1, 1, 2, Id}, .Type = Type, .Name = std::move(Name)};
	}

	auto AddFunctionCall(Durin::DMaterialFunction& Caller, Durin::DMaterialFunctionInterface& Callee) -> void
	{
		using namespace Durin;
		auto Expressions = CaptureFunctionExpressions(Caller).Expressions;
		const FGuid CallId{0x538d091e, 1, 2, static_cast<uint32>(Expressions.size() + 1)};
		const auto& Output = Callee.GetFunctionSignature().Outputs[0];
		auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>(CallId);
		Call->Function = &Callee; Call->FunctionOutputs = {{Output.Id, Output.Type}};
		auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Expressions[1].Get());
		ASSERT_NE(Terminal, nullptr);
		Terminal->Source = {Call.Get(), 0, Output.Id};
		Expressions.emplace_back(Call.Get());
		std::vector<DMaterialExpression*> Values;
		for (const auto& Expression : Expressions) Values.push_back(Expression.Get());
		ASSERT_TRUE(Caller.SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Caller.GetFunctionSignature(), Values)));
	}
}
