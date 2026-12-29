#pragma once

#include "TypedMaterialGraphTestFixture.h"
#include "Graph/MaterialGraphCommands.h"

namespace Durin::Testing
{
	using FTestExpressionInput = std::pair<FGuid, MaterialEditor::GraphEditInternals::FExpressionInputKey>;

	inline auto ExpressionInput(FGuid Node, uint32 Index, FGuid Port = {}) -> FTestExpressionInput
	{
		if (Port.IsValid()) return {Node, Port};
		return {Node, Index};
	}

	inline auto ResolvePin(const MaterialEditor::DMaterialGraph& Graph, EMaterialProperty Property) -> const MaterialEditor::FMaterialGraphPin*
	{
		const auto* Root = Graph.GetRootNode();
		return Root ? Root->FindInputPin(Property) : nullptr;
	}

	inline auto OutputView(const MaterialEditor::DMaterialGraph& Graph, const FMaterialProgramLink& Link)
		-> const MaterialEditor::FMaterialGraphOutputPinView*
	{
		const auto* Pin = ResolvePin(Graph, Link);
		return Pin ? &Pin->GetOwningNode()->GetView().Outputs[Pin->DisplayIndex] : nullptr;
	}

	inline auto ResolvePin(const MaterialEditor::DMaterialGraph& Graph, const FTestExpressionInput& Input) -> const MaterialEditor::FMaterialGraphPin*
	{
		const auto* Node = Graph.FindNode(Input.first);
		return Node ? std::visit([&](auto Key) { return Node->FindInputPin(Key); }, Input.second) : nullptr;
	}

	template<class T>
	auto ResolvePin(const MaterialEditor::DMaterialGraphNode& Node, const T& Key) -> const MaterialEditor::FMaterialGraphPin*
	{
		return ResolvePin(*Cast<MaterialEditor::DMaterialGraph>(Node.GetOuter()), Key);
	}

	template<class T>
	auto InputView(const MaterialEditor::DMaterialGraph& Graph, const T& Key) -> const MaterialEditor::FMaterialGraphPinView*
	{
		const auto* Pin = ResolvePin(Graph, Key);
		return Pin ? &Pin->GetOwningNode()->GetView().Inputs[Pin->DisplayIndex] : nullptr;
	}

	template<class A, class B>
	auto TryCreateConnection(MaterialEditor::DMaterialGraph& Graph, const A& First, const B& Second, bool Replace = false,
		bool Mode = true) -> bool
	{
		return Graph.GetSchema().TryCreateConnection(ResolvePin(Graph, First), ResolvePin(Graph, Second), Replace, Mode);
	}

	inline auto FindExpression(DObject* Owner, FGuid Id) -> DMaterialExpression*
	{
		return Owner ? FindMaterialExpression(FMaterialExpressionEditing::GetExpressions(*Owner), Id) : nullptr;
	}

	inline auto WriteInputDefault(DObject* Owner, const FTestExpressionInput& Target, FMaterialInputDefault Value,
		bool Mode = true) -> MaterialEditor::FMaterialGraphCommandResult
	{
		return MaterialEditor::GraphEditInternals::WriteInputDefault(Owner, FindExpression(Owner, Target.first), Target.second, std::move(Value), Mode);
	}
}
