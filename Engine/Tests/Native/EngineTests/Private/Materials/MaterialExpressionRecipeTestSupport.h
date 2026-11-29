#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/Material.h"
#include "DObject/Archive.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Class.h"

namespace Durin::Testing
{
	inline auto ParameterVector4(const FMaterialParameterValue& Value) -> FVector4
	{
		if (Value.GetType() == EMaterialParameterType::Vector2) return FVector4(Value.GetVector2(), 0, 0);
		if (Value.GetType() == EMaterialParameterType::Vector) return FVector4(Value.GetVector(), 0);
		return Value.GetVector4();
	}
	constexpr auto MakeCanonicalNodeId(uint32 Index) -> FGuid
	{ return {0x4d350001u, 0x7a6b4c21u, 0x91d2e3f4u, Index + 1u}; }
	inline auto MakeLink(DMaterialExpression& Expression) -> FMaterialExpressionInput
	{ return {&Expression}; }
	// Select and append XY and X to turn a spatial position into ordinary color data.
	struct FTestXYXChannels
	{
		TStrongObjectPtr<DMaterialExpressionComponentMask> XY{NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None)};
		TStrongObjectPtr<DMaterialExpressionComponentMask> X{NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None)};
		TStrongObjectPtr<DMaterialExpressionAppendVector> Result{NewObject<DMaterialExpressionAppendVector>(nullptr, NAME_None)};

		explicit FTestXYXChannels(DMaterialExpression* Source)
		{
			XY->Id = FGuid::NewGuid();
			X->Id = FGuid::NewGuid();
			Result->Id = FGuid::NewGuid();
			XY->Input = X->Input = {Source};
			XY->SetChannels({true, true, false, false});
			Result->A = {XY.Get()};
			Result->B = {X.Get()};
		}
	};

	struct FTestMaterialExpressionGraph
	{
		std::vector<TStrongObjectPtr<DMaterialExpression>> Expressions;
		FMaterialRootInputs Outputs;
		FMaterialGraphPresentation Presentation;
		uint32 NextId = 0;
		std::unordered_map<FGuid, EMaterialProgramValueType> Types;
		auto Apply(DMaterial& Material) const -> FMaterialProgramValidationResult
		{
			std::vector<DMaterialExpression*> Values;
			for (const auto& Expression : Expressions) Values.push_back(Expression.Get());
			auto Result = Material.SetMaterialExpressions(Values, Outputs);
			if (Result && !Presentation.Nodes.empty()) Material.SetMaterialGraphPresentation(Presentation);
			return Result;
		}
		auto SetParameterDefaults(std::span<const FMaterialParameterDefinition> Definitions) -> void
		{
			for (auto& Expression : Expressions)
			{
				const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get());
				if (!Parameter) continue;
				const auto Definition = std::ranges::find(Definitions, Parameter->Metadata.Id, &FMaterialParameterDefinition::Id);
				check(Definition != Definitions.end());
				if (auto* E = Cast<DMaterialExpressionScalarParameter>(Expression.Get())) E->DefaultValue = Definition->Value.GetScalar();
				else if (auto* E = Cast<DMaterialExpressionVector4Parameter>(Expression.Get())) E->DefaultValue = ParameterVector4(Definition->Value);
				else if (auto* E = Cast<DMaterialExpressionTextureParameter>(Expression.Get()))
				{
					const auto& Value = Definition->Value.GetTexture();
					E->DefaultValue = Value;
				}
			}
		}
		auto Add(MIR::FInstruction Opcode, EMaterialProgramValueType Type,
			std::vector<FMaterialExpressionInput> Inputs, FGuid ParameterId, FMaterialProgramLiteral Literal,
			std::span<const FMaterialParameterDefinition> Definitions = Durin::AssetForge::Builtins::GetPBRMaterialParameterDefinitions()) -> DMaterialExpression&
		{
			DMaterialExpression* Expression = nullptr;
			if (MIR::Matches(Opcode, MIR::EParameter::Parameter) || MIR::Matches(Opcode, MIR::EParameter::TextureParameter)
				|| MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameter2D))
			{
				const auto Definition = std::ranges::find(Definitions, ParameterId, &FMaterialParameterDefinition::Id);
				check(Definition != Definitions.end());
				switch (Definition->Value.GetType())
				{
				case EMaterialParameterType::Scalar:
					{ auto* E = NewObject<DMaterialExpressionScalarParameter>(nullptr, NAME_None); E->DefaultValue = Definition->Value.GetScalar();
					E->bHasRange = Definition->bHasRange; E->MinimumValue = Definition->MinimumValue; E->MaximumValue = Definition->MaximumValue; Expression = E; break; }
				case EMaterialParameterType::Vector2:
				case EMaterialParameterType::Vector:
				case EMaterialParameterType::Vector4:
					{ auto* E = NewObject<DMaterialExpressionVector4Parameter>(nullptr, NAME_None); E->DefaultValue = ParameterVector4(Definition->Value); Expression = E; break; }
				case EMaterialParameterType::Texture:
					{ DMaterialExpressionTextureParameter* E = MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameter2D)
						? NewObject<DMaterialExpressionTextureSampleParameter2D>(nullptr, NAME_None) : NewObject<DMaterialExpressionTextureParameter>(nullptr, NAME_None); const auto& V = Definition->Value.GetTexture();
					E->DefaultValue = V; E->TextureUsage = Definition->TextureUsage; Expression = E; break; }
				}
				Cast<DMaterialExpressionParameter>(Expression)->Metadata = {Definition->Id, Definition->Name, Definition->DisplayName,
					Definition->GroupName, Definition->SortOrder, Definition->Presentation};
			}
			else if (MIR::Matches(Opcode, MIR::FConstant{}))
			{
				if (Type == EMaterialProgramValueType::Float) { auto* E = NewObject<DMaterialExpressionScalarConstant>(nullptr, NAME_None); E->Value = Literal.X; Expression = E; }
				if (Type == EMaterialProgramValueType::Float2) { auto* E = NewObject<DMaterialExpressionVector2Constant>(nullptr, NAME_None); E->Value = {Literal.X, Literal.Y}; Expression = E; }
				if (Type == EMaterialProgramValueType::Float3) { auto* E = NewObject<DMaterialExpressionVector3Constant>(nullptr, NAME_None); E->Value = {Literal.X, Literal.Y, Literal.Z}; Expression = E; }
				if (Type == EMaterialProgramValueType::Float4) { auto* E = NewObject<DMaterialExpressionVector4Constant>(nullptr, NAME_None); E->Value = {Literal.X, Literal.Y, Literal.Z, Literal.W}; Expression = E; }
			}
			else do
			{
				if (MIR::Matches(Opcode, MIR::EOperator::Add))
				{
					Expression = NewObject<DMaterialExpressionAdd>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::TextureCoordinates))
				{
					Expression = NewObject<DMaterialExpressionTextureCoordinates>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Lerp))
				{
					Expression = NewObject<DMaterialExpressionLerp>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Multiply))
				{
					Expression = NewObject<DMaterialExpressionMultiply>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Maximum))
				{
					Expression = NewObject<DMaterialExpressionMaximum>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Normalize))
				{
					Expression = NewObject<DMaterialExpressionNormalize>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Saturate))
				{
					Expression = NewObject<DMaterialExpressionSaturate>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Clamp))
				{
					Expression = NewObject<DMaterialExpressionClamp>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sine))
				{
					Expression = NewObject<DMaterialExpressionSine>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Cosine))
				{
					Expression = NewObject<DMaterialExpressionCosine>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Dot))
				{
					Expression = NewObject<DMaterialExpressionDot>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Cross))
				{
					Expression = NewObject<DMaterialExpressionCross>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Length))
				{
					Expression = NewObject<DMaterialExpressionLength>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Distance))
				{
					Expression = NewObject<DMaterialExpressionDistance>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Pow))
				{
					Expression = NewObject<DMaterialExpressionPow>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::OneMinus))
				{
					Expression = NewObject<DMaterialExpressionOneMinus>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Absolute))
				{
					Expression = NewObject<DMaterialExpressionAbsolute>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sqrt))
				{
					Expression = NewObject<DMaterialExpressionSqrt>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Exp))
				{
					Expression = NewObject<DMaterialExpressionExp>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Log))
				{
					Expression = NewObject<DMaterialExpressionLog>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Floor))
				{
					Expression = NewObject<DMaterialExpressionFloor>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Ceil))
				{
					Expression = NewObject<DMaterialExpressionCeil>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Round))
				{
					Expression = NewObject<DMaterialExpressionRound>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Frac))
				{
					Expression = NewObject<DMaterialExpressionFrac>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Fmod))
				{
					Expression = NewObject<DMaterialExpressionFmod>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Step))
				{
					Expression = NewObject<DMaterialExpressionStep>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::SmoothStep))
				{
					Expression = NewObject<DMaterialExpressionSmoothStep>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sign))
				{
					Expression = NewObject<DMaterialExpressionSign>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Reflect))
				{
					Expression = NewObject<DMaterialExpressionReflect>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::WorldPosition))
				{
					Expression = NewObject<DMaterialExpressionWorldPosition>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ECustomData::PrimitiveCustomData))
				{
					Expression = NewObject<DMaterialExpressionPrimitiveCustomData>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ECustomData::InstanceCustomData))
				{
					Expression = NewObject<DMaterialExpressionInstanceCustomData>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::FVertexInterpolator{}))
				{
					Expression = NewObject<DMaterialExpressionVertexInterpolator>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::Time))
				{
					Expression = NewObject<DMaterialExpressionTime>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::CameraPosition))
				{
					Expression = NewObject<DMaterialExpressionCameraPosition>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::CameraVector))
				{
					Expression = NewObject<DMaterialExpressionCameraVector>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ProceduralSkyRadiance))
				{
					Expression = NewObject<DMaterialExpressionProceduralSkyRadiance>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ObjectPosition))
				{
					Expression = NewObject<DMaterialExpressionObjectPosition>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::VertexNormal))
				{
					Expression = NewObject<DMaterialExpressionVertexNormal>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ScreenPosition))
				{
					Expression = NewObject<DMaterialExpressionScreenPosition>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ViewSize))
				{
					Expression = NewObject<DMaterialExpressionViewSize>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::StaticBool))
				{
					Expression = NewObject<DMaterialExpressionStaticBool>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::StaticSwitch))
				{
					Expression = NewObject<DMaterialExpressionStaticSwitch>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::QualitySwitch))
				{
					Expression = NewObject<DMaterialExpressionQualitySwitch>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::FeatureLevelSwitch))
				{
					Expression = NewObject<DMaterialExpressionFeatureLevelSwitch>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformPosition))
				{
					Expression = NewObject<DMaterialExpressionTransformPosition>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformDirection))
				{
					Expression = NewObject<DMaterialExpressionTransformDirection>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformNormal))
				{
					Expression = NewObject<DMaterialExpressionTransformNormal>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETexture::TextureSample2D))
				{
					Expression = NewObject<DMaterialExpressionTextureSample2D>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::UVChannel))
				{
					Expression = NewObject<DMaterialExpressionTextureCoordinates>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::Splat3))
				{
					Expression = NewObject<DMaterialExpressionSplat3>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Subtract))
				{
					Expression = NewObject<DMaterialExpressionSubtract>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::FMakeMaterialAttributes{}))
				{
					Expression = NewObject<DMaterialExpressionMakeMaterialAttributes>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::FSwizzle{}))
				{
					{
					auto* Mask = NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None);
					Mask->SelectFirstComponents(Type);
					Expression = Mask;
					break;
					}
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::Splat2))
				{
					Expression = NewObject<DMaterialExpressionSplat2>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::MakeFloat2))
				{
					Expression = NewObject<DMaterialExpressionMakeVector2>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::BlendNormalsRNM))
				{
					Expression = NewObject<DMaterialExpressionBlendNormalsRNM>(nullptr, NAME_None); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::BlendMaterialAttributes))
				{
					Expression = NewObject<DMaterialExpressionBlendMaterialAttributes>(nullptr, NAME_None); break;
				}
				else
				{
					check(false); break;
				}
			} while (false);
			check(Expression);
			if (auto* Declaration = Cast<DMaterialExpressionStaticBool>(Expression))
				Declaration->DeclarationId = FGuid::NewGuid();
			Expression->Id = MakeCanonicalNodeId(NextId++);
			if (auto* Width = Expression->GetClass()->FindPropertyByName("ResultType"))
				*static_cast<EMaterialProgramValueType*>(Width->GetValuePtr(Expression)) = Type;
			uint32 Index = 0;
			Expression->VisitStoredInputs([&](uint32, FMaterialExpressionInput& Input) {
				if (Index < Inputs.size()) Input = Inputs[Index];
				++Index;
			});
			Types.emplace(Expression->Id, Type);
			Expressions.emplace_back(Expression);
			if (MIR::Matches(Opcode, MIR::EParameter::Parameter) && (Type == EMaterialProgramValueType::Float2 || Type == EMaterialProgramValueType::Float3))
			{
				auto* Mask = NewObject<DMaterialExpressionComponentMask>(nullptr, NAME_None);
				Mask->Id = MakeCanonicalNodeId(NextId++); Mask->Input = {Expression, 5}; Mask->SelectFirstComponents(Type);
				Types[Expression->Id] = EMaterialProgramValueType::Float4; Types.emplace(Mask->Id, Type);
				Expressions.emplace_back(Mask); return *Mask;
			}
			return *Expression;
		}
	};
}
