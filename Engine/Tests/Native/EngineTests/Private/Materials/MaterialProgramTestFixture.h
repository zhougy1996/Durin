#pragma once

#include "CoreMinimal.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

#include "MaterialTestSupport.h"
#include "Materials/MaterialFunction.h"
#include "Editor/EditorTransactionTestSupport.h"

#include "DObject/DefaultObjectGraph.h"
#include "DObject/MathStructs.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionBuild.h"
#include "StaticMesh/StaticMeshDerivedData.h"


namespace
{
	auto CaptureMaterialExpressions(const Durin::DMaterial& Material) -> Durin::Testing::FTestMaterialExpressionGraph
	{
		Durin::Testing::FTestMaterialExpressionGraph Graph;
		Graph.Outputs = Material.CaptureRootInputs();
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			Graph.Expressions.emplace_back(Durin::DuplicateObject(Expression.Get(), Durin::GetTransientPackage(), Durin::NAME_None).value());
		const auto Rebind = [&](Durin::FMaterialExpressionInput& Input) {
			if (!Input.Expression) return;
			const auto Source = std::ranges::find_if(Graph.Expressions, [&](const auto& E) { return E->Id == Input.GetExpressionId(); });
			if (Source != Graph.Expressions.end()) Input.Expression = Source->Get();
		};
		for (const auto& Node : Graph.Expressions) Durin::VisitStoredMaterialInputs(*Node, Rebind);
		Rebind(Graph.Outputs.Attributes);
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions()) Rebind(Graph.Outputs.Get(Field.Property).Connection);
		return Graph;
	}

	auto MakeDefaultMaterialCompilerIR() -> Durin::MIR::FModule
	{
		Durin::MIR::FGraphBuilder Empty(std::span<Durin::DMaterialExpression* const>{});
		return Empty.FinishSurface({}).IR;
	}

	auto MakeSyntheticMaterialCompilerInput() -> Durin::MIR::FCompilerInput
	{
		auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
		std::vector<Durin::DMaterialExpression*> Expressions;
		for (const auto& Expression : Recipe.Expressions) Expressions.push_back(Expression.Get());
		Durin::MIR::FGraphBuilder Context(Expressions);
		auto Built = Context.FinishSurface(Recipe.Outputs);
		check(Built);
		Durin::MIR::FCompilerInput Input{{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters),
			.Sources = std::move(Built.Sources)}};
		Input.Environment.CompilerIdentity = "slang-test-build;target=spirv;profile=spirv_1_5";
		Input.Environment.Target = Durin::VulkanShaderTarget;
		Input.Environment.Dependencies = {
			{"/Engine/MaterialTemplate.slang", {11, 12}},
			{"/Engine/StaticMeshBasePass.slang", {21, 22}}};
		return Input;
	}

	auto ReorderIndependentMaterialIRNodes(Durin::MIR::FCompilerInput& Input) -> void
	{
		// Detached IR requires dependencies before consumers. Reverse ready-node
		// priority to exercise equivalent orderings without violating that contract.
		const auto Count = static_cast<uint32>(Input.IR.Nodes.size());
		std::vector<uint32> Pending(Count), Remapping(Count);
		std::vector<std::vector<uint32>> Consumers(Count);
		std::set<uint32> Ready;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			Pending[Index] = static_cast<uint32>(Input.IR.Nodes[Index].Inputs.size());
			for (const auto Dependency : Input.IR.Nodes[Index].Inputs) Consumers.at(Dependency).push_back(Index);
			if (Pending[Index] == 0) Ready.insert(Index);
		}
		std::vector<Durin::MIR::FNode> Nodes;
		while (!Ready.empty())
		{
			const auto Index = *Ready.rbegin(); Ready.erase(Index);
			auto Node = Input.IR.Nodes[Index];
			for (auto& Dependency : Node.Inputs) Dependency = Remapping[Dependency];
			Remapping[Index] = static_cast<uint32>(Nodes.size());
			Nodes.push_back(std::move(Node));
			for (const auto Consumer : Consumers[Index]) if (--Pending[Consumer] == 0) Ready.insert(Consumer);
		}
		check(Nodes.size() == Count);
		Input.IR.Nodes = std::move(Nodes);
		for (auto& Root : Input.IR.AttributeRoots)
			if (Root.bExpression) Root.ExpressionIndex = Remapping[Root.ExpressionIndex];
		if (Input.IR.bAggregateAttributes)
			Input.IR.AggregateAttributesIndex = Remapping[Input.IR.AggregateAttributesIndex];
		for (auto& Source : Input.Sources) Source.ExpressionIndex = Remapping[Source.ExpressionIndex];
	}

	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}
}
