#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin::MaterialBuildPrivate
{
	// Checks the canonical format's structural constraints and returns its encoded size.
	auto ValidateCanonicalIR(const MIR::FModule& IR) -> std::expected<size_t, std::string>;

	inline constexpr uint8 InvalidInstructionNumber = 255;

	inline auto EncodeInstruction(const MIR::FInstruction& Instruction) -> uint8
	{
		return std::visit([](const auto& Value) -> uint8 {
			using T = std::remove_cvref_t<decltype(Value)>;
			if constexpr (std::same_as<T, MIR::FConstant>) return 0;
			if constexpr (std::same_as<T, MIR::FShaderFunctionCall>) return 87;
			if constexpr (std::same_as<T, MIR::FSwizzle>) return 21;
			if constexpr (std::same_as<T, MIR::FCollectionParameter>) return 45;
			if constexpr (std::same_as<T, MIR::FVertexInterpolator>) return 76;
			if constexpr (std::same_as<T, MIR::FMakeMaterialAttributes>) return 34;
			if constexpr (std::same_as<T, MIR::FParameter>)
			{
				switch (Value.Op)
				{
				case MIR::EParameter::Parameter: return 1;
				case MIR::EParameter::TextureParameter: return 2;
				}
			}
			if constexpr (std::same_as<T, MIR::FOperator>)
			{
				switch (Value.Op)
				{
				case MIR::EOperator::Add: return 5;
				case MIR::EOperator::Subtract: return 6;
				case MIR::EOperator::Multiply: return 7;
				case MIR::EOperator::Divide: return 8;
				case MIR::EOperator::Minimum: return 9;
				case MIR::EOperator::Maximum: return 10;
				case MIR::EOperator::Negate: return 11;
				case MIR::EOperator::OneMinus: return 12;
				case MIR::EOperator::Absolute: return 13;
				case MIR::EOperator::Saturate: return 14;
				case MIR::EOperator::Normalize: return 15;
				case MIR::EOperator::Clamp: return 16;
				case MIR::EOperator::Lerp: return 17;
				case MIR::EOperator::DecodeNormalRG: return 28;
				case MIR::EOperator::BlendNormalsRNM: return 29;
				case MIR::EOperator::Sine: return 32;
				case MIR::EOperator::Cosine: return 33;
				case MIR::EOperator::Dot: return 49;
				case MIR::EOperator::Cross: return 50;
				case MIR::EOperator::Length: return 51;
				case MIR::EOperator::Distance: return 52;
				case MIR::EOperator::Pow: return 53;
				case MIR::EOperator::Sqrt: return 54;
				case MIR::EOperator::Exp: return 55;
				case MIR::EOperator::Log: return 56;
				case MIR::EOperator::Floor: return 57;
				case MIR::EOperator::Ceil: return 58;
				case MIR::EOperator::Round: return 59;
				case MIR::EOperator::Frac: return 60;
				case MIR::EOperator::Fmod: return 61;
				case MIR::EOperator::Step: return 62;
				case MIR::EOperator::SmoothStep: return 63;
				case MIR::EOperator::Sign: return 64;
				case MIR::EOperator::Reflect: return 65;
				}
			}
			if constexpr (std::same_as<T, MIR::EComposite>)
			{
				switch (Value)
				{
				case MIR::EComposite::MakeFloat2: return 18;
				case MIR::EComposite::MakeFloat3: return 19;
				case MIR::EComposite::MakeFloat4: return 20;
				case MIR::EComposite::Splat2: return 22;
				case MIR::EComposite::Splat3: return 23;
				case MIR::EComposite::Splat4: return 24;
				}
			}
			if constexpr (std::same_as<T, MIR::FTextureRead>)
			{
				switch (Value.Op)
				{
				case MIR::ETexture::TextureSample2D: return 4;
				case MIR::ETexture::TextureSampleCube: return 80;
				}
			}
			if constexpr (std::same_as<T, MIR::FSceneTextureRead>)
			{
				switch (Value.Op)
				{
				case MIR::ESceneTexture::SceneTexture: return 82;
				case MIR::ESceneTexture::SceneDepth: return 83;
				}
			}
			if constexpr (std::same_as<T, MIR::FTransform>)
			{
				switch (Value.Op)
				{
				case MIR::ETransform::TransformPosition: return 46;
				case MIR::ETransform::TransformDirection: return 47;
				case MIR::ETransform::TransformNormal: return 48;
				}
			}
			if constexpr (std::same_as<T, MIR::FCustomDataRead>)
			{
				switch (Value.Op)
				{
				case MIR::ECustomData::PrimitiveCustomData: return 77;
				case MIR::ECustomData::InstanceCustomData: return 78;
				}
			}
			if constexpr (std::same_as<T, MIR::EExternal>)
			{
				switch (Value)
				{
				case MIR::EExternal::UVChannel: return 31;
				case MIR::EExternal::WorldPosition: return 43;
				case MIR::EExternal::Time: return 44;
				case MIR::EExternal::CameraPosition: return 66;
				case MIR::EExternal::CameraVector: return 67;
				case MIR::EExternal::ObjectPosition: return 68;
				case MIR::EExternal::VertexNormal: return 69;
				case MIR::EExternal::ScreenPosition: return 70;
				case MIR::EExternal::ViewSize: return 71;
				case MIR::EExternal::VertexColor: return 84;
				case MIR::EExternal::ViewOriginHigh: return 85;
				case MIR::EExternal::ViewOriginLow: return 86;
				}
			}
			if constexpr (std::same_as<T, MIR::EAuthoring>)
			{
				switch (Value)
				{
				case MIR::EAuthoring::FunctionInput: return 35;
				case MIR::EAuthoring::FunctionOutput: return 36;
				case MIR::EAuthoring::FunctionCall: return 37;
				case MIR::EAuthoring::GetMaterialAttributes: return 38;
				case MIR::EAuthoring::SetMaterialAttributes: return 39;
				case MIR::EAuthoring::TextureSampleParameter2D: return 40;
				case MIR::EAuthoring::TextureSampleParameterCube: return 81;
				case MIR::EAuthoring::TextureCoordinates: return 41;
				case MIR::EAuthoring::AppendVector: return 42;
				case MIR::EAuthoring::StaticBool: return 72;
				case MIR::EAuthoring::StaticSwitch: return 73;
				case MIR::EAuthoring::QualitySwitch: return 74;
				case MIR::EAuthoring::FeatureLevelSwitch: return 75;
				case MIR::EAuthoring::BlendMaterialAttributes: return 79;
				}
			}
			return InvalidInstructionNumber;
		}, Instruction);
	}

	using FLegacyInstructionPayload = std::variant<std::monostate,
		FMaterialProgramLiteral, std::string, MIR::FSwizzle, MIR::FCollectionParameter,
		FMaterialTransformPayload, MIR::FCustomDataRead, MIR::FTextureRead, MIR::FSceneTextureRead>;

	inline auto EncodeMaterialInstructionPayload(const MIR::FInstruction& Instruction) -> FLegacyInstructionPayload
	{
		return std::visit([](const auto& Value) -> FLegacyInstructionPayload {
			using T = std::remove_cvref_t<decltype(Value)>;
			if constexpr (std::same_as<T, MIR::FConstant>) return Value.Literal;
			else if constexpr (std::same_as<T, MIR::FParameter>) return Value.Name;
			else if constexpr (std::same_as<T, MIR::FShaderFunctionCall>) return std::string(Value.GetIdentity());
			else if constexpr (std::same_as<T, MIR::FTransform>) return Value.Spaces;
			else if constexpr (std::same_as<T, MIR::FTextureRead>)
			{
				if (Value.bExplicitMode) return Value;
				return std::monostate{};
			}
			else if constexpr (std::same_as<T, MIR::FSwizzle>
				|| std::same_as<T, MIR::FCollectionParameter>
				|| std::same_as<T, MIR::FCustomDataRead>
				|| std::same_as<T, MIR::FSceneTextureRead>) return Value;
			else return std::monostate{};
		}, Instruction);
	}

}
