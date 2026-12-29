#pragma once

#include "CoreMinimal.h"
#include "MaterialExpressionTestFactory.h"
#include "MaterialGraphOperations.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/Material.h"
#include "DObject/Archive.h"
#include "DObject/DObjectGlobals.h"

namespace Durin::Testing
{
	inline auto GetConstantExpressionClass(EMaterialProgramValueType Type) -> DClass*
	{
		switch (Type)
		{
		case EMaterialProgramValueType::Float: return DMaterialExpressionScalarConstant::StaticClass();
		case EMaterialProgramValueType::Float2: return DMaterialExpressionVector2Constant::StaticClass();
		case EMaterialProgramValueType::Float3: return DMaterialExpressionVector3Constant::StaticClass();
		case EMaterialProgramValueType::Float4: return DMaterialExpressionVector4Constant::StaticClass();
		default: return nullptr;
		}
	}

	inline auto GetNumericParameterExpressionClass(EMaterialProgramValueType Type) -> DClass*
	{
		if (Type == EMaterialProgramValueType::Float) return DMaterialExpressionScalarParameter::StaticClass();
		if (Type == EMaterialProgramValueType::Float4) return DMaterialExpressionVector4Parameter::StaticClass();
		return nullptr;
	}

	template<class TTerminal>
	auto FindFunctionTerminal(MaterialEditor::DMaterialGraph& Graph, const FGuid& PortId) -> MaterialEditor::DMaterialGraphNode*
	{
		for (const auto& Node : Graph.GetNodes())
			if (auto* Terminal = Cast<TTerminal>(Node->GetMaterialExpression()); Terminal && Terminal->Port.Id == PortId)
				return Node.Get();
		return nullptr;
	}

	// Replay can rebuild graph nodes. Capture selection identities while the returned nodes are live.
	inline auto GraphNodeId(MaterialEditor::DMaterialGraphNode* Node) -> FGuid { return Node->GetView().Node.Id; }
	inline auto CreatedNodeId(MaterialEditor::DMaterialGraphNode* Node) -> std::optional<FGuid>
	{
		if (!Node) return std::nullopt;
		return GraphNodeId(Node);
	}
	inline auto CreateGraphConstant(MaterialEditor::DMaterialGraph& Graph, float Value = 0.f,
		int32 X = 0, int32 Y = 0, bool Mode = false) -> std::optional<FGuid>
	{
		auto Constant = MakeGraphExpression<DMaterialExpressionScalarConstant>();
		Constant->Value = Value;
		return CreatedNodeId(Graph.CreateExpression(*Constant.Get(), X, Y, Mode));
	}
	inline auto ResolvePin(const MaterialEditor::DMaterialGraph& Graph, const FMaterialProgramLink& Link) -> const MaterialEditor::FMaterialGraphPin*
	{
		const auto* Node = Graph.FindNode(Link.SourceNodeId);
		if (!Node) return nullptr;
		const auto& Outputs = Node->GetView().Outputs;
		const auto Pin = std::ranges::find_if(Outputs, [&](const auto& Output) {
			return Link.SourceOutputId.IsValid() ? Output.PortId == Link.SourceOutputId : Output.OutputIndex == Link.SourceOutputIndex;
		});
		return Pin == Outputs.end() ? nullptr : Node->GetOutputPin(static_cast<int32>(Pin - Outputs.begin()));
	}

	inline auto CreateGraphCatalogNode(MaterialEditor::DMaterialGraph& Graph,
		const DClass* ExpressionClass,
		FMaterialProgramLink Input = {}, int32 X = 0, int32 Y = 0, bool Mode = false)
		-> std::optional<std::vector<FGuid>>
	{
		const auto* Source = Input.SourceNodeId.IsValid() ? ResolvePin(Graph, Input) : nullptr;
		if (Input.SourceNodeId.IsValid() && !Source)
			return std::nullopt;
		std::vector<MaterialEditor::DMaterialGraphNode*> AuxiliaryNodes;
		auto Created = MaterialEditor::MakeCreationAction(ExpressionClass).PerformAction(Graph, X, Y, Source, Mode, &AuxiliaryNodes);
		if (!Created) return std::nullopt;
		std::vector<FGuid> Ids{GraphNodeId(Created)};
		for (auto* Node : AuxiliaryNodes) Ids.push_back(GraphNodeId(Node));
		return Ids;
	}
}
