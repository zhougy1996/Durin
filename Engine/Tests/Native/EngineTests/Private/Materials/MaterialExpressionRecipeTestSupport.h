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
		TStrongObjectPtr<DMaterialExpressionComponentMask> XY{NewObject<DMaterialExpressionComponentMask>()};
		TStrongObjectPtr<DMaterialExpressionComponentMask> X{NewObject<DMaterialExpressionComponentMask>()};
		TStrongObjectPtr<DMaterialExpressionAppendVector> Result{NewObject<DMaterialExpressionAppendVector>()};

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
					{ auto* E = NewObject<DMaterialExpressionScalarParameter>(); E->DefaultValue = Definition->Value.GetScalar();
					E->bHasRange = Definition->bHasRange; E->MinimumValue = Definition->MinimumValue; E->MaximumValue = Definition->MaximumValue; Expression = E; break; }
				case EMaterialParameterType::Vector2:
				case EMaterialParameterType::Vector:
				case EMaterialParameterType::Vector4:
					{ auto* E = NewObject<DMaterialExpressionVector4Parameter>(); E->DefaultValue = ParameterVector4(Definition->Value); Expression = E; break; }
				case EMaterialParameterType::Texture:
					{ DMaterialExpressionTextureParameter* E = MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameter2D)
						? NewObject<DMaterialExpressionTextureSampleParameter2D>() : NewObject<DMaterialExpressionTextureParameter>(); const auto& V = Definition->Value.GetTexture();
					E->DefaultValue = V; E->TextureUsage = Definition->TextureUsage; Expression = E; break; }
				}
				Cast<DMaterialExpressionParameter>(Expression)->Metadata = {Definition->Id, Definition->Name, Definition->DisplayName,
					Definition->GroupName, Definition->SortOrder, Definition->Presentation};
			}
			else if (MIR::Matches(Opcode, MIR::FConstant{}))
			{
				if (Type == EMaterialProgramValueType::Float) { auto* E = NewObject<DMaterialExpressionScalarConstant>(); E->Value = Literal.X; Expression = E; }
				if (Type == EMaterialProgramValueType::Float2) { auto* E = NewObject<DMaterialExpressionVector2Constant>(); E->Value = {Literal.X, Literal.Y}; Expression = E; }
				if (Type == EMaterialProgramValueType::Float3) { auto* E = NewObject<DMaterialExpressionVector3Constant>(); E->Value = {Literal.X, Literal.Y, Literal.Z}; Expression = E; }
				if (Type == EMaterialProgramValueType::Float4) { auto* E = NewObject<DMaterialExpressionVector4Constant>(); E->Value = {Literal.X, Literal.Y, Literal.Z, Literal.W}; Expression = E; }
			}
			else do
			{
				if (MIR::Matches(Opcode, MIR::EOperator::Add))
				{
					Expression = NewObject<DMaterialExpressionAdd>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::TextureCoordinates))
				{
					Expression = NewObject<DMaterialExpressionTextureCoordinates>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Lerp))
				{
					Expression = NewObject<DMaterialExpressionLerp>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Multiply))
				{
					Expression = NewObject<DMaterialExpressionMultiply>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Maximum))
				{
					Expression = NewObject<DMaterialExpressionMaximum>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Normalize))
				{
					Expression = NewObject<DMaterialExpressionNormalize>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Saturate))
				{
					Expression = NewObject<DMaterialExpressionSaturate>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Clamp))
				{
					Expression = NewObject<DMaterialExpressionClamp>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sine))
				{
					Expression = NewObject<DMaterialExpressionSine>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Cosine))
				{
					Expression = NewObject<DMaterialExpressionCosine>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Dot))
				{
					Expression = NewObject<DMaterialExpressionDot>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Cross))
				{
					Expression = NewObject<DMaterialExpressionCross>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Length))
				{
					Expression = NewObject<DMaterialExpressionLength>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Distance))
				{
					Expression = NewObject<DMaterialExpressionDistance>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Pow))
				{
					Expression = NewObject<DMaterialExpressionPow>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::OneMinus))
				{
					Expression = NewObject<DMaterialExpressionOneMinus>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Absolute))
				{
					Expression = NewObject<DMaterialExpressionAbsolute>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sqrt))
				{
					Expression = NewObject<DMaterialExpressionSqrt>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Exp))
				{
					Expression = NewObject<DMaterialExpressionExp>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Log))
				{
					Expression = NewObject<DMaterialExpressionLog>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Floor))
				{
					Expression = NewObject<DMaterialExpressionFloor>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Ceil))
				{
					Expression = NewObject<DMaterialExpressionCeil>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Round))
				{
					Expression = NewObject<DMaterialExpressionRound>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Frac))
				{
					Expression = NewObject<DMaterialExpressionFrac>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Fmod))
				{
					Expression = NewObject<DMaterialExpressionFmod>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Step))
				{
					Expression = NewObject<DMaterialExpressionStep>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::SmoothStep))
				{
					Expression = NewObject<DMaterialExpressionSmoothStep>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Sign))
				{
					Expression = NewObject<DMaterialExpressionSign>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Reflect))
				{
					Expression = NewObject<DMaterialExpressionReflect>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::WorldPosition))
				{
					Expression = NewObject<DMaterialExpressionWorldPosition>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ECustomData::PrimitiveCustomData))
				{
					Expression = NewObject<DMaterialExpressionPrimitiveCustomData>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ECustomData::InstanceCustomData))
				{
					Expression = NewObject<DMaterialExpressionInstanceCustomData>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::FVertexInterpolator{}))
				{
					Expression = NewObject<DMaterialExpressionVertexInterpolator>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::Time))
				{
					Expression = NewObject<DMaterialExpressionTime>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::CameraPosition))
				{
					Expression = NewObject<DMaterialExpressionCameraPosition>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::CameraVector))
				{
					Expression = NewObject<DMaterialExpressionCameraVector>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ProceduralSkyRadiance))
				{
					Expression = NewObject<DMaterialExpressionProceduralSkyRadiance>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ObjectPosition))
				{
					Expression = NewObject<DMaterialExpressionObjectPosition>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::VertexNormal))
				{
					Expression = NewObject<DMaterialExpressionVertexNormal>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ScreenPosition))
				{
					Expression = NewObject<DMaterialExpressionScreenPosition>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::ViewSize))
				{
					Expression = NewObject<DMaterialExpressionViewSize>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::StaticBool))
				{
					Expression = NewObject<DMaterialExpressionStaticBool>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::StaticSwitch))
				{
					Expression = NewObject<DMaterialExpressionStaticSwitch>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::QualitySwitch))
				{
					Expression = NewObject<DMaterialExpressionQualitySwitch>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::FeatureLevelSwitch))
				{
					Expression = NewObject<DMaterialExpressionFeatureLevelSwitch>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformPosition))
				{
					Expression = NewObject<DMaterialExpressionTransformPosition>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformDirection))
				{
					Expression = NewObject<DMaterialExpressionTransformDirection>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETransform::TransformNormal))
				{
					Expression = NewObject<DMaterialExpressionTransformNormal>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::ETexture::TextureSample2D))
				{
					Expression = NewObject<DMaterialExpressionTextureSample2D>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EExternal::UVChannel))
				{
					Expression = NewObject<DMaterialExpressionTextureCoordinates>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::Splat3))
				{
					Expression = NewObject<DMaterialExpressionSplat3>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::Subtract))
				{
					Expression = NewObject<DMaterialExpressionSubtract>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::FMakeMaterialAttributes{}))
				{
					Expression = NewObject<DMaterialExpressionMakeMaterialAttributes>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::FSwizzle{}))
				{
					{
					auto* Mask = NewObject<DMaterialExpressionComponentMask>();
					Mask->SelectFirstComponents(Type);
					Expression = Mask;
					break;
					}
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::Splat2))
				{
					Expression = NewObject<DMaterialExpressionSplat2>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EComposite::MakeFloat2))
				{
					Expression = NewObject<DMaterialExpressionMakeVector2>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EOperator::BlendNormalsRNM))
				{
					Expression = NewObject<DMaterialExpressionBlendNormalsRNM>(); break;
				}
				else if (MIR::Matches(Opcode, MIR::EAuthoring::BlendMaterialAttributes))
				{
					Expression = NewObject<DMaterialExpressionBlendMaterialAttributes>(); break;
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
			if (auto* Read = Cast<DMaterialExpressionCustomData>(Expression)) Read->ComponentCount = uint32(Type) + 1;
			uint32 Index = 0;
			Expression->VisitStoredInputs([&](uint32, FMaterialExpressionInput& Input) {
				if (Index < Inputs.size()) Input = Inputs[Index];
				++Index;
			});
			Types.emplace(Expression->Id, Type);
			Expressions.emplace_back(Expression);
			if (MIR::Matches(Opcode, MIR::EParameter::Parameter) && (Type == EMaterialProgramValueType::Float2 || Type == EMaterialProgramValueType::Float3))
			{
				auto* Mask = NewObject<DMaterialExpressionComponentMask>();
				Mask->Id = MakeCanonicalNodeId(NextId++); Mask->Input = {Expression, 5}; Mask->SelectFirstComponents(Type);
				Types[Expression->Id] = EMaterialProgramValueType::Float4; Types.emplace(Mask->Id, Type);
				Expressions.emplace_back(Mask); return *Mask;
			}
			return *Expression;
		}
	};
}
