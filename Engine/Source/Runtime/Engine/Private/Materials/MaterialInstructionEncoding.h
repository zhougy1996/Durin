#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"

namespace Durin::MaterialBuildPrivate
{
	inline constexpr uint8 InvalidInstructionNumber = 255;

	inline auto EncodeInstruction(const MIR::FInstruction& Instruction) -> uint8
	{
		return std::visit([](const auto& Value) -> uint8 {
			using T = std::remove_cvref_t<decltype(Value)>;
			if constexpr (std::same_as<T, MIR::FConstant>) return 0;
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
				case MIR::EExternal::ProceduralSkyRadiance: return 85;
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

	inline auto DecodeInstructionNumber(uint8 Number) -> MIR::FInstruction
	{
		switch (Number)
		{
		case 0: return MIR::FConstant{};
		case 1: return MIR::FParameter{MIR::EParameter::Parameter, {}};
		case 2: return MIR::FParameter{MIR::EParameter::TextureParameter, {}};
		case 4: return MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false};
		case 5: return MIR::FOperator{MIR::EOperator::Add};
		case 6: return MIR::FOperator{MIR::EOperator::Subtract};
		case 7: return MIR::FOperator{MIR::EOperator::Multiply};
		case 8: return MIR::FOperator{MIR::EOperator::Divide};
		case 9: return MIR::FOperator{MIR::EOperator::Minimum};
		case 10: return MIR::FOperator{MIR::EOperator::Maximum};
		case 11: return MIR::FOperator{MIR::EOperator::Negate};
		case 12: return MIR::FOperator{MIR::EOperator::OneMinus};
		case 13: return MIR::FOperator{MIR::EOperator::Absolute};
		case 14: return MIR::FOperator{MIR::EOperator::Saturate};
		case 15: return MIR::FOperator{MIR::EOperator::Normalize};
		case 16: return MIR::FOperator{MIR::EOperator::Clamp};
		case 17: return MIR::FOperator{MIR::EOperator::Lerp};
		case 18: return MIR::EComposite::MakeFloat2;
		case 19: return MIR::EComposite::MakeFloat3;
		case 20: return MIR::EComposite::MakeFloat4;
		case 21: return MIR::FSwizzle{};
		case 22: return MIR::EComposite::Splat2;
		case 23: return MIR::EComposite::Splat3;
		case 24: return MIR::EComposite::Splat4;
		case 28: return MIR::FOperator{MIR::EOperator::DecodeNormalRG};
		case 29: return MIR::FOperator{MIR::EOperator::BlendNormalsRNM};
		case 31: return MIR::EExternal::UVChannel;
		case 32: return MIR::FOperator{MIR::EOperator::Sine};
		case 33: return MIR::FOperator{MIR::EOperator::Cosine};
		case 34: return MIR::FMakeMaterialAttributes{};
		case 35: return MIR::EAuthoring::FunctionInput;
		case 36: return MIR::EAuthoring::FunctionOutput;
		case 37: return MIR::EAuthoring::FunctionCall;
		case 38: return MIR::EAuthoring::GetMaterialAttributes;
		case 39: return MIR::EAuthoring::SetMaterialAttributes;
		case 40: return MIR::EAuthoring::TextureSampleParameter2D;
		case 41: return MIR::EAuthoring::TextureCoordinates;
		case 42: return MIR::EAuthoring::AppendVector;
		case 43: return MIR::EExternal::WorldPosition;
		case 44: return MIR::EExternal::Time;
		case 45: return MIR::FCollectionParameter{};
		case 46: return MIR::FTransform{MIR::ETransform::TransformPosition, {}};
		case 47: return MIR::FTransform{MIR::ETransform::TransformDirection, {}};
		case 48: return MIR::FTransform{MIR::ETransform::TransformNormal, {}};
		case 49: return MIR::FOperator{MIR::EOperator::Dot};
		case 50: return MIR::FOperator{MIR::EOperator::Cross};
		case 51: return MIR::FOperator{MIR::EOperator::Length};
		case 52: return MIR::FOperator{MIR::EOperator::Distance};
		case 53: return MIR::FOperator{MIR::EOperator::Pow};
		case 54: return MIR::FOperator{MIR::EOperator::Sqrt};
		case 55: return MIR::FOperator{MIR::EOperator::Exp};
		case 56: return MIR::FOperator{MIR::EOperator::Log};
		case 57: return MIR::FOperator{MIR::EOperator::Floor};
		case 58: return MIR::FOperator{MIR::EOperator::Ceil};
		case 59: return MIR::FOperator{MIR::EOperator::Round};
		case 60: return MIR::FOperator{MIR::EOperator::Frac};
		case 61: return MIR::FOperator{MIR::EOperator::Fmod};
		case 62: return MIR::FOperator{MIR::EOperator::Step};
		case 63: return MIR::FOperator{MIR::EOperator::SmoothStep};
		case 64: return MIR::FOperator{MIR::EOperator::Sign};
		case 65: return MIR::FOperator{MIR::EOperator::Reflect};
		case 66: return MIR::EExternal::CameraPosition;
		case 67: return MIR::EExternal::CameraVector;
		case 68: return MIR::EExternal::ObjectPosition;
		case 69: return MIR::EExternal::VertexNormal;
		case 70: return MIR::EExternal::ScreenPosition;
		case 71: return MIR::EExternal::ViewSize;
		case 72: return MIR::EAuthoring::StaticBool;
		case 73: return MIR::EAuthoring::StaticSwitch;
		case 74: return MIR::EAuthoring::QualitySwitch;
		case 75: return MIR::EAuthoring::FeatureLevelSwitch;
		case 76: return MIR::FVertexInterpolator{};
		case 77: return MIR::FCustomDataRead{0, MIR::ECustomData::PrimitiveCustomData};
		case 78: return MIR::FCustomDataRead{0, MIR::ECustomData::InstanceCustomData};
		case 79: return MIR::EAuthoring::BlendMaterialAttributes;
		case 80: return MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSampleCube, false};
		case 81: return MIR::EAuthoring::TextureSampleParameterCube;
		case 82: return MIR::FSceneTextureRead{EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Linear, MIR::ESceneTexture::SceneTexture};
		case 83: return MIR::FSceneTextureRead{EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Linear, MIR::ESceneTexture::SceneDepth};
		case 85: return MIR::EExternal::ProceduralSkyRadiance;
		default: return std::monostate{};
		}
	}

	// Translation schema tags follow the original payload order. The typed
	// instruction variant has its own order and can evolve independently.
	using FLegacyInstructionPayload = std::variant<std::monostate,
		FMaterialProgramLiteral, std::string, MIR::FSwizzle, MIR::FCollectionParameter,
		FMaterialTransformPayload, MIR::FCustomDataRead, MIR::FTextureRead, MIR::FSceneTextureRead>;

	inline auto EncodeMaterialInstructionPayload(const MIR::FInstruction& Instruction) -> FLegacyInstructionPayload
	{
		return std::visit([](const auto& Value) -> FLegacyInstructionPayload {
			using T = std::remove_cvref_t<decltype(Value)>;
			if constexpr (std::same_as<T, MIR::FConstant>) return Value.Literal;
			else if constexpr (std::same_as<T, MIR::FParameter>) return Value.Name;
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

	inline auto DecodeMaterialInstruction(uint8 Number, FLegacyInstructionPayload Payload) -> MIR::FInstruction
	{
		auto Instruction = DecodeInstructionNumber(Number);
		const bool Valid = std::visit([&](auto& Value) -> bool {
			using T = std::remove_cvref_t<decltype(Value)>;
			if constexpr (std::same_as<T, MIR::FConstant>)
			{
				if (const auto* Data = std::get_if<FMaterialProgramLiteral>(&Payload)) { Value.Literal = *Data; return true; }
			}
			else if constexpr (std::same_as<T, MIR::FParameter>)
			{
				if (auto* Name = std::get_if<std::string>(&Payload)) { Value.Name = std::move(*Name); return true; }
			}
			else if constexpr (std::same_as<T, MIR::FTransform>)
			{
				if (const auto* Data = std::get_if<FMaterialTransformPayload>(&Payload)) { Value.Spaces = *Data; return true; }
			}
			else if constexpr (std::same_as<T, MIR::FTextureRead>)
			{
				if (const auto* Data = std::get_if<T>(&Payload)) { Value.Mode = Data->Mode; Value.bExplicitMode = true; return true; }
				return std::holds_alternative<std::monostate>(Payload);
			}
			else if constexpr (std::same_as<T, MIR::FSceneTextureRead>)
			{
				if (const auto* Data = std::get_if<T>(&Payload)) { Value.SceneTextureId = Data->SceneTextureId; Value.Filter = Data->Filter; return true; }
			}
			else if constexpr (std::same_as<T, MIR::FCustomDataRead>)
			{
				if (const auto* Data = std::get_if<T>(&Payload)) { Value.Index = Data->Index; return true; }
			}
			else if constexpr (std::same_as<T, MIR::FSwizzle> || std::same_as<T, MIR::FCollectionParameter>)
			{
				if (const auto* Data = std::get_if<T>(&Payload)) { Value = *Data; return true; }
			}
			else return !std::same_as<T, std::monostate> && std::holds_alternative<std::monostate>(Payload);
			return false;
		}, Instruction);
		if (!Valid) return std::monostate{};
		return Instruction;
	}
}
