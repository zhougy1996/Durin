#pragma once

#include "MaterialGraph.h"

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionInputs.h"
#include "FunctionPortTestFixture.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "TypedMaterialGraphTestFixture.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "StandardMaterialFunctionTestFixture.h"
#include "Misc/MountPathTestSupport.h"
#include "MaterialGraphOperations.h"
#include "Graph/MaterialGraphCommands.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "MaterialAssetCreation.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Workspace/MaterialEditorWorkspace.h"
#include "Widgets/MaterialPreviewFraming.h"

#include "MaterialTestSupport.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Asset.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transaction.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Texture/Texture2D.h"

#include <gtest/gtest.h>

#include "NativeDObjectTestSupport.h"


namespace
{
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	auto HasGraphDiagnostics(DObject& Owner) -> bool
	{
		const auto* Material = Cast<DMaterial>(&Owner);
		const auto& Collection = Material ? Material->GetExpressionCollection() : Cast<DMaterialFunction>(&Owner)->GetExpressionCollection();
		std::vector<DMaterialExpression*> Nodes;
		for (auto& E : Collection.Expressions) Nodes.push_back(E.Get());
		const auto Result = Material ? MIR::FGraphBuilder::ValidateSurface(Nodes, Material->CaptureRootInputs())
			: MIR::FGraphBuilder::ValidateFunction(Nodes);
		return !Result && !Result.Diagnostics.empty();
	}


	struct FExpressionGraphSnapshot
	{
		std::vector<TStrongObjectPtr<DMaterialExpression>> Expressions;
		std::vector<FGuid> Sources;
		auto CaptureNode(DMaterialExpression& Expression) -> void
		{
			auto* Copy = DuplicateObject(&Expression, Durin::GetTransientPackage(), NAME_None).value();
			VisitStoredMaterialInputs(*Copy, [&](FMaterialExpressionInput& Input) {
				Sources.push_back(Input.GetExpressionId());
				Input.Expression.Reset();
			});
			Expressions.emplace_back(Copy);
		}
		FMaterialFunctionSignature Signature;
		auto operator==(const FExpressionGraphSnapshot& Other) const -> bool
		{
			if (Signature != Other.Signature || Sources != Other.Sources || Expressions.size() != Other.Expressions.size()) return false;
			for (size_t Index = 0; Index < Expressions.size(); ++Index)
			{
				if (Expressions[Index]->GetClass() != Other.Expressions[Index]->GetClass()) return false;
				bool Identical = true;
				Expressions[Index]->GetClass()->ForEachProperty([&](FProperty* Property) {
					if (Property->NamePrivate == FName("EditorLayout")) return;
					Identical &= ArePropertyValuesIdentical(Property, Expressions[Index].Get(), 0, Other.Expressions[Index].Get(), 0);
				});
				if (!Identical) return false;
			}
			return true;
		}
	};
	auto CaptureExpressions(const DMaterial& Material) -> FExpressionGraphSnapshot
	{
		FExpressionGraphSnapshot Result;
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			Result.CaptureNode(*Expression);
		return Result;
	}

	auto CaptureExpressions(const DMaterialFunction& Function) -> FExpressionGraphSnapshot
	{
		FExpressionGraphSnapshot Result;
		Result.Signature = Function.GetFunctionSignature();
		for (const auto& Expression : Function.GetExpressionCollection().Expressions)
			Result.CaptureNode(*Expression);
		return Result;
	}

	template<class T, class TOwner> auto FindExpression(const TOwner& Material, FGuid Id) -> const T*
	{
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			if (Expression->Id == Id) return Cast<T>(Expression.Get());
		return nullptr;
	}

	auto FindViewNode(const FMaterialGraphView& View, const FGuid& Id)
		-> const FMaterialGraphNodeView*
	{
		const auto It = std::ranges::find(View.Nodes, Id,
			[](const FMaterialGraphNodeView& Node) { return Node.Node.Id; });
		return It == View.Nodes.end() ? nullptr : &*It;
	}

	auto ReadVector4Parameter(const DMaterial& Material, FName Name, FVector4& Value) -> bool
	{
		const auto* Definition = Material.FindParameterDefinition(Name);
		FResolvedMaterialParameter Resolved;
		if (!Definition || !Material.ResolveParameterValueByInfo(Definition->GetParameterInfo(), Resolved)
			|| Resolved.Value.GetType() != EMaterialParameterType::Vector4) return false;
		Value = Resolved.Value.GetVector4();
		return true;
	}

	auto PrepareAuthoredMaterialProgram(const DMaterial& Material) -> FMaterialProgramPreparationResult
	{
		FMaterialCompilerEnvironment Environment;
		Environment.CompilerIdentity = "material-graph-operations-test";
		Environment.Target = Durin::VulkanShaderTarget;
		auto Capture = SnapshotMaterialCompilerInput(Material, Environment);
		if (!Capture) return {.Diagnostics = std::move(Capture.Diagnostics)};
		return PrepareMaterialProgram(Capture.Snapshot->Input);
	}

	auto MakeExpandedGraphMaterial(const char* Name) -> DMaterial*
	{
		DMaterial* Material = NewObject<DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Material)
			|| !DMaterialGraph::Create(*Material)->Layout({}, false)) return nullptr;
		return Material;
	}
}
