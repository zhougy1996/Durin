#pragma once

#include "CoreMinimal.h"
#include "DObject/Class.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionVector.h"
#include "Graph/MaterialGraphInteraction.h"

#include "MaterialGraphOperations.h"
#include "Graph/MaterialGraphValueTypes.h"
#include "Materials/Material.h"

namespace Durin::MaterialEditor
{
	// Keep canvas, framing and automatic layout on the same node-specific geometry.
	inline auto IsHeaderOnlyGraphNode(const FMaterialGraphNodeView& Node) -> bool
	{
		return !Node.Node.bMaterialOutput && Node.Inputs.empty() && Node.Outputs.size() <= 1
			&& (Node.Node.IsConstant()
			|| Node.Node.ExpressionClass == DMaterialExpressionTime::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionWorldPosition::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionStaticBool::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionCameraPosition::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionCameraVector::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionObjectPosition::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionVertexNormal::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionScreenPosition::StaticClass()
			|| Node.Node.ExpressionClass == DMaterialExpressionViewSize::StaticClass());
	}

	inline auto IsCompactGraphOperation(const FMaterialGraphNodeView& Node) -> bool
	{
		return (Node.Node.ExpressionClass && Node.Node.ExpressionClass->IsChildOf(DMaterialExpressionOperandArithmetic::StaticClass())
			&& Node.Node.ExpressionClass != DMaterialExpressionQualitySwitch::StaticClass()
			&& Node.Node.ExpressionClass != DMaterialExpressionFeatureLevelSwitch::StaticClass()
			&& Node.Node.ExpressionClass != DMaterialExpressionStaticSwitch::StaticClass())
			|| Node.Node.ExpressionClass == DMaterialExpressionComponentMask::StaticClass();
	}

	inline auto GraphNodeWidth(const FMaterialGraphNodeView& Node) -> float
	{
		if (!Node.Node.bMaterialOutput && Node.Node.IsConstant())
			return 112.0f + 32.0f * static_cast<float>(Node.Node.ResultType);
		if (IsHeaderOnlyGraphNode(Node)) return 160.0f;
		if (Node.Node.IsNumericParameter()) return 192.0f;
		return IsCompactGraphOperation(Node) ? 160.0f : FMaterialGraphGeometry::GetMetrics().NodeWidth;
	}

	inline constexpr float GraphTexturePreviewSize = 88.0f;

	inline auto HasGraphTexturePreview(const FMaterialGraphNodeView& Node) -> bool
	{
		const auto& Descriptor = Node.Node;
		if (const auto* Sample = std::get_if<FMaterialGraphSampleInfo>(&Descriptor.Data))
			return Sample->Sample.bParameter && Sample->Sample.Dimension == EMaterialTextureDimension::Texture2D;
		return std::holds_alternative<FMaterialGraphParameterInfo>(Descriptor.Data)
			&& (Descriptor.ResultType == EMaterialProgramValueType::Texture2D || Descriptor.ResultType == EMaterialProgramValueType::TextureCube);
	}

	inline auto HasCompactTextureHeader(const FMaterialGraphNodeView& Node) -> bool
	{
		if (const auto* Sample = std::get_if<FMaterialGraphSampleInfo>(&Node.Node.Data)) return Sample->Sample.bParameter;
		return HasGraphTexturePreview(Node);
	}

	inline auto GraphNodeHeaderHeight(const FMaterialGraphNodeView& Node) -> float
	{
		return HasCompactTextureHeader(Node) ? 24.0f : FMaterialGraphGeometry::GetMetrics().HeaderHeight;
	}

	inline auto GraphNodePinRowHeight(const FMaterialGraphNodeView& Node) -> float
	{
		return HasGraphTexturePreview(Node) ? 18.0f : FMaterialGraphGeometry::GetMetrics().PinRowHeight;
	}

	inline auto GraphNodePinOffset(const FMaterialGraphNodeView& Node) -> float
	{
		const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
		if (IsHeaderOnlyGraphNode(Node) || Node.Node.IsNumericParameter())
			return Metrics.HeaderHeight * 0.5f;
		return GraphNodeHeaderHeight(Node) + Metrics.BodyPadding
			+ (IsCompactGraphOperation(Node) || HasCompactTextureHeader(Node) ? 0.0f : Metrics.SecondaryHeight);
	}

	inline auto GraphTexturePreviewTop(const FMaterialGraphNodeView& Node, size_t InputCount) -> float
	{
		return GraphNodePinOffset(Node) + GraphNodePinRowHeight(Node)
			* std::max(0.0f, static_cast<float>(InputCount) - 0.5f);
	}

	inline auto GraphNodeHeight(const FMaterialGraphNodeView& Node, size_t InputCount, size_t OutputCount) -> float
	{
		const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
		if (IsHeaderOnlyGraphNode(Node)) return Metrics.HeaderHeight;
		if (Node.Node.IsNumericParameter())
			return Metrics.HeaderHeight + Metrics.SecondaryHeight;
		const auto Rows = std::max({InputCount, OutputCount, size_t(1)});
		const float PinHeight = GraphNodePinOffset(Node) + GraphNodePinRowHeight(Node) * Rows;
		if (HasGraphTexturePreview(Node))
			return std::max(PinHeight, GraphTexturePreviewTop(Node, InputCount) + GraphTexturePreviewSize) + Metrics.BodyPadding;
		return PinHeight + Metrics.BodyPadding;
	}

	inline auto GraphNodeHeight(const FMaterialGraphNodeView& Node) -> float
	{
		return GraphNodeHeight(Node, Node.Inputs.size(), Node.Outputs.size());
	}

	inline auto GraphOutputLabel(const FMaterialGraphNodeView& Node, size_t Index) -> std::string
	{
		const auto& Pin = Node.Outputs[Index];
		return IsHeaderOnlyGraphNode(Node)
			|| (Node.Outputs.size() == 1 && !Pin.PortId.IsValid() && Pin.Name == GetProgramTypeName(Pin.Type))
			? std::string{} : Pin.Name;
	}

	inline auto FormatGraphNumericValue(EMaterialProgramValueType Type,
		const FMaterialProgramLiteral& Value, int Precision = 4) -> std::string
	{
		const std::array Components{Value.X, Value.Y, Value.Z, Value.W};
		if (Type > EMaterialProgramValueType::Float4) return {};
		std::string Text;
		for (size_t Index = 0; Index <= static_cast<size_t>(Type); ++Index)
		{
			if (Index) Text += ", ";
			Text += std::format("{:.{}g}", Components[Index] == 0 ? 0.0f : Components[Index], Precision);
		}
		return Type == EMaterialProgramValueType::Float ? Text : "(" + Text + ")";
	}

	struct FMaterialGraphNodeDisplay
	{
		std::string Title;
		std::string Subtitle;
		std::optional<FMaterialProgramLiteral> Value;
	};

	inline auto MakeGraphNodeDisplay(const FMaterialGraphNodeView& Node,
		const DMaterial* Material = nullptr) -> FMaterialGraphNodeDisplay
	{
		FMaterialGraphNodeDisplay Display{Node.PrimaryLabel, Node.SecondaryLabel};
		if (Node.Node.bMaterialOutput) return Display;
		if (Node.Node.IsConstant())
		{
			Display.Value = Node.Node.GetConstantLiteral();
			Display.Title = FormatGraphNumericValue(Node.Node.ResultType, *Display.Value);
			Display.Subtitle = std::format("Constant ({})", GetProgramTypeName(Node.Node.ResultType));
		}
		else if (Node.Node.IsNumericParameter() && Material)
		{
			FResolvedMaterialParameter Resolved;
			if (const auto* Definition = Material->FindParameterDefinition(Node.Node.GetParameterId());
				Definition && Material->ResolveParameterValueByInfo(Definition->GetParameterInfo(), Resolved))
			{
				Display.Value = ReadParameterLiteral(Resolved.Value);
				Display.Subtitle = FormatGraphNumericValue(GetProgramType(Resolved.Value.GetType()), *Display.Value);
			}
		}
		return Display;
	}
}
