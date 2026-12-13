#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialIR.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionVector.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "EngineTestSupport.h"

// Independent expanded PBR expressions; production assets use the standard recipes.
namespace Durin::Testing
{
	inline auto MakePBRMaterialExpressionsForTest() -> FTestMaterialExpressionGraph
	{
		InitializeDObjectSystem();
		using Role = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole;
		const auto& BaseIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::BaseColor);
		const auto& NormalIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Normal);
		const auto& MetallicIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Metallic);
		const auto& RoughnessIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Roughness);
		const auto& AmbientOcclusionIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::AmbientOcclusion);
		const auto& EmissiveIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Emissive);
		const auto& OpacityIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Opacity);
		const auto& OpacityMaskIds = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::OpacityMask);
		FTestMaterialExpressionGraph Graph;
		std::vector<std::pair<FGuid, FGuid>> UVExpressions;
		Graph.Expressions.reserve(MaterialProgramMaxNodeCount);
		auto AddNode = [&](MIR::FInstruction Opcode,
			EMaterialProgramValueType Type,
			std::vector<FMaterialExpressionInput> Inputs = {},
			FGuid ParameterId = {},
			FMaterialProgramLiteral Literal = {})
			-> DMaterialExpression& {
			return Graph.Add(Opcode, Type, std::move(Inputs), ParameterId, Literal);
		};
		auto Parameter = [&](FGuid Id, EMaterialProgramValueType Type)
			-> DMaterialExpression& {
			return AddNode(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}}, Type, {}, Id);
		};
		auto Sample = [&](FGuid TextureId) -> DMaterialExpression& {
			auto& Texture = AddNode(
				MIR::FInstruction{MIR::FParameter{MIR::EParameter::TextureParameter, {}}},
				EMaterialProgramValueType::Texture2D, {}, TextureId);
			auto& UV = AddNode(
				MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}},
				EMaterialProgramValueType::Float2);
			UVExpressions.emplace_back(UV.Id, TextureId);
			return AddNode(
				MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}},
				EMaterialProgramValueType::Float4,
				{MakeLink(Texture), MakeLink(UV)});
		};
		auto Swizzle = [&](DMaterialExpression& Source,
			EMaterialProgramValueType Type,
			std::initializer_list<uint8> Mask) -> DMaterialExpression& {
			auto& Node = AddNode(
				MIR::FInstruction{MIR::FSwizzle{}}, Type, {MakeLink(Source)});
			std::array<bool, 4> Selected{};
			for (uint8 Channel : Mask) Selected.at(Channel) = true;
			Cast<DMaterialExpressionComponentMask>(&Node)->SetChannels(Selected);
			return Node;
		};
		auto Unary = [&](MIR::FInstruction Opcode,
			DMaterialExpression& Input) -> DMaterialExpression& {
			return AddNode(Opcode, Graph.Types.at(Input.Id), {MakeLink(Input)});
		};
		auto Binary = [&](MIR::FInstruction Opcode,
			DMaterialExpression& A,
			DMaterialExpression& B) -> DMaterialExpression& {
			return AddNode(Opcode, Graph.Types.at(A.Id), {MakeLink(A), MakeLink(B)});
		};
		auto Constant = [&](EMaterialProgramValueType Type,
			float X, float Y = 0.0f, float Z = 0.0f, float W = 0.0f)
			-> DMaterialExpression& {
			return AddNode(MIR::FInstruction{MIR::FConstant{}}, Type, {}, {},
				{.X = X, .Y = Y, .Z = Z, .W = W});
		};

		auto& BaseParameter = Parameter(
			BaseIds.Value,
			EMaterialProgramValueType::Float3);
		auto& BaseSample = Sample(BaseIds.Texture);
		auto& BaseRgb = Swizzle(
			BaseSample, EMaterialProgramValueType::Float3, {0, 1, 2});
		auto& BaseSaturated = Unary(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, BaseParameter);
		auto& BaseColor = Binary(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, BaseSaturated, BaseRgb);

		auto& NormalParameter = Parameter(
			NormalIds.Value,
			EMaterialProgramValueType::Float3);
		auto& NormalSample = Sample(NormalIds.Texture);
		const auto NormalLink = FMaterialExpressionInput{&NormalSample, 1};
		auto& Normal = AddNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::BlendNormalsRNM}},
			EMaterialProgramValueType::Float3, {MakeLink(NormalParameter), NormalLink});

		auto MakeScalarProduct = [&](FGuid ParameterId, FGuid TextureId,
			uint8 Component) -> DMaterialExpression& {
			auto& Value = Parameter(
				ParameterId, EMaterialProgramValueType::Float);
			auto& TextureSample = Sample(TextureId);
			auto& Channel = Swizzle(
				TextureSample, EMaterialProgramValueType::Float, {Component});
			auto& SaturatedValue = Unary(
				MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, Value);
			auto& SaturatedChannel = Unary(
				MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, Channel);
			return Binary(
				MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				SaturatedValue, SaturatedChannel);
		};

		auto& Metallic = MakeScalarProduct(
			MetallicIds.Value, MetallicIds.Texture, 2);
		auto& RoughnessProduct = MakeScalarProduct(
			RoughnessIds.Value, RoughnessIds.Texture, 1);
		auto& RoughnessMinimum = Constant(
			EMaterialProgramValueType::Float, 0.045f);
		auto& RoughnessMaximum = Constant(
			EMaterialProgramValueType::Float, 1.0f);
		auto& Roughness = AddNode(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Clamp}},
			EMaterialProgramValueType::Float,
			{MakeLink(RoughnessProduct), MakeLink(RoughnessMinimum),
				MakeLink(RoughnessMaximum)});
		auto& AmbientOcclusion = MakeScalarProduct(
			AmbientOcclusionIds.Value, AmbientOcclusionIds.Texture, 0);

		auto& EmissiveParameter = Parameter(
			EmissiveIds.Value,
			EMaterialProgramValueType::Float3);
		auto& EmissiveSample = Sample(EmissiveIds.Texture);
		auto& EmissiveRgb = Swizzle(
			EmissiveSample, EMaterialProgramValueType::Float3, {0, 1, 2});
		auto& Zero3 = Constant(
			EMaterialProgramValueType::Float3, 0.0f, 0.0f, 0.0f);
		auto& PositiveEmissive = Binary(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Maximum}}, EmissiveParameter, Zero3);
		auto& PositiveEmissiveSample = Binary(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Maximum}}, EmissiveRgb, Zero3);
		auto& Emissive = Binary(
			MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}},
			PositiveEmissive, PositiveEmissiveSample);

		auto& Opacity = MakeScalarProduct(
			OpacityIds.Value, OpacityIds.Texture, 3);
		auto& OpacityMask = MakeScalarProduct(
			OpacityMaskIds.Value, OpacityMaskIds.Texture, 0);

		Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection = MakeLink(BaseColor);
		Graph.Outputs.Get(EMaterialProperty::MP_Normal).Connection = MakeLink(Normal);
		Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection = MakeLink(Metallic);
		Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = MakeLink(Roughness);
		Graph.Outputs.Get(EMaterialProperty::MP_AmbientOcclusion).Connection = MakeLink(AmbientOcclusion);
		Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = MakeLink(Emissive);
		Graph.Outputs.Get(EMaterialProperty::MP_Opacity).Connection = MakeLink(Opacity);
		Graph.Outputs.Get(EMaterialProperty::MP_OpacityMask).Connection = MakeLink(OpacityMask);

		auto AppendNode = [&](MIR::FInstruction Opcode, EMaterialProgramValueType Type,
			std::vector<FMaterialExpressionInput> Inputs = {}, FGuid ParameterId = {}, FMaterialProgramLiteral Literal = {}) -> FMaterialExpressionInput {
			return MakeLink(AddNode(Opcode, Type, std::move(Inputs), ParameterId, Literal));
		};
		auto AppendSwizzleScalar = [&](FMaterialExpressionInput Source, uint8 Component) {
			const auto Link = AppendNode(MIR::FInstruction{MIR::FSwizzle{}},
				EMaterialProgramValueType::Float, {Source});
			Cast<DMaterialExpressionComponentMask>(Graph.Expressions.back().Get())->SetChannels({Component == 0, Component == 1, Component == 2, Component == 3});
			return Link;
		};

		// Complete UV expression slots after assigning the stable surface node identities.
		std::vector<TStrongObjectPtr<DMaterialExpression>> SurfaceNodes = std::move(Graph.Expressions);
		Graph.Expressions.clear();
		Graph.Expressions.reserve(MaterialProgramMaxNodeCount);
		Graph.NextId = static_cast<uint32>(SurfaceNodes.size());
		for (auto& Node : SurfaceNodes)
		{
			const auto UVExpression = std::ranges::find(UVExpressions, Node->Id,
				&std::pair<FGuid, FGuid>::first);
			if (UVExpression == UVExpressions.end())
			{
				Graph.Expressions.push_back(std::move(Node));
				continue;
			}
			const FGuid PreservedId = Node->Id;
			const Role TextureRole = Durin::AssetForge::Builtins::MaterialParameters::FindBuiltinParameterRole(
				UVExpression->second,
				Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::Texture);
			const auto Ids = Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(TextureRole);
			const auto Channel = AppendNode(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
				EMaterialProgramValueType::Float, {}, Ids.UVChannel);
			const auto UV = AppendNode(MIR::FInstruction{MIR::EExternal::UVChannel},
				EMaterialProgramValueType::Float2, {Channel});
			const auto Scale = AppendNode(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
				EMaterialProgramValueType::Float2, {}, Ids.UVScale);
			const auto Scaled = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				EMaterialProgramValueType::Float2, {UV, Scale});
			const auto Rotation = AppendNode(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
				EMaterialProgramValueType::Float, {}, Ids.UVRotation);
			const auto Sine = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}},
				EMaterialProgramValueType::Float, {Rotation});
			const auto Cosine = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}},
				EMaterialProgramValueType::Float, {Rotation});
			const auto X = AppendSwizzleScalar(Scaled, 0);
			const auto Y = AppendSwizzleScalar(Scaled, 1);
			const auto CX = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				EMaterialProgramValueType::Float, {Cosine, X});
			const auto SY = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				EMaterialProgramValueType::Float, {Sine, Y});
			const auto SX = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				EMaterialProgramValueType::Float, {Sine, X});
			const auto CY = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}},
				EMaterialProgramValueType::Float, {Cosine, Y});
			const auto RotatedX = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}},
				EMaterialProgramValueType::Float, {CX, SY});
			const auto RotatedY = AppendNode(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}},
				EMaterialProgramValueType::Float, {SX, CY});
			const auto Rotated = AppendNode(MIR::FInstruction{MIR::EComposite::MakeFloat2},
				EMaterialProgramValueType::Float2, {RotatedX, RotatedY});
			const auto Offset = AppendNode(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
				EMaterialProgramValueType::Float2, {}, Ids.UVOffset);
			auto* Final = Cast<DMaterialExpressionAdd>(Node.Get());
			check(Final && Final->Id == PreservedId);
			Final->A = Rotated; Final->B = Offset;
			Graph.Expressions.push_back(std::move(Node));
		}
		return Graph;
	}

}
