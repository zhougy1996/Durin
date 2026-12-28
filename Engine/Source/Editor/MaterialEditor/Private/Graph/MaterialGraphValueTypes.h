#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialFunctionTypes.h"

namespace Durin::MaterialEditor
{
	inline constexpr std::array FunctionPortTypes{
		EMaterialProgramValueType::Float, EMaterialProgramValueType::Float2,
		EMaterialProgramValueType::Float3, EMaterialProgramValueType::Float4,
		EMaterialProgramValueType::Texture2D, EMaterialProgramValueType::TextureCube,
		EMaterialProgramValueType::MaterialAttributes
	};

	inline auto InitialFunctionDefault(EMaterialProgramValueType Type) -> EMaterialFunctionDefaultKind
	{
		using Kind = EMaterialFunctionDefaultKind;
		if (Type <= EMaterialProgramValueType::Float4) return Kind::Numeric;
		if (Type == EMaterialProgramValueType::MaterialAttributes) return Kind::MaterialAttributes;
		return Kind::None;
	}

	inline auto ForEachFunctionDefault(const FMaterialFunctionSignature& Signature, const FMaterialFunctionPort& Port,
		auto Add) -> void
	{
		using Kind = EMaterialFunctionDefaultKind;
		Add("Required input", Kind::None, FGuid{});
		const auto Initial = InitialFunctionDefault(Port.Type);
		if (Initial != Kind::None) Add(Initial == Kind::Numeric ? "Numeric" : "Surface", Initial, FGuid{});
		if (Port.Type == EMaterialProgramValueType::Float2) Add("UV channel 0", Kind::UV0, FGuid{});
		for (const auto& Input : Signature.Inputs)
			if (Input.Type == Port.Type && Input.Id != Port.Id) Add("Use " + Input.Name, Kind::Input, Input.Id);
	}

	inline auto ChangeFunctionPortType(FMaterialFunctionPort Port, EMaterialProgramValueType Type) -> FMaterialFunctionPort
	{
		if (Port.Type != Type && Port.Default.IsSet()) Port.Default = {.Kind = InitialFunctionDefault(Type)};
		Port.Type = Type;
		return Port;
	}

	inline auto DescribeFunctionDefault(const FMaterialFunctionDefault& Value) -> std::string
	{
		switch (Value.Kind)
		{
		case EMaterialFunctionDefaultKind::None: return "Required input";
		case EMaterialFunctionDefaultKind::Numeric: return std::format("Default: ({:g}, {:g}, {:g}, {:g})", Value.Numeric.X, Value.Numeric.Y, Value.Numeric.Z, Value.Numeric.W);
		case EMaterialFunctionDefaultKind::MaterialAttributes: return "Default: declared Surface attributes";
		case EMaterialFunctionDefaultKind::Input: return "Default: another function input";
		case EMaterialFunctionDefaultKind::UV0: return "Default: UV channel 0";
		}
		return "Unknown default";
	}
	inline auto GetProgramType(EMaterialParameterType Type)
		-> EMaterialProgramValueType
	{
		switch (Type)
		{
		case EMaterialParameterType::Scalar: return EMaterialProgramValueType::Float;
		case EMaterialParameterType::Vector2: return EMaterialProgramValueType::Float2;
		case EMaterialParameterType::Vector: return EMaterialProgramValueType::Float3;
		case EMaterialParameterType::Vector4: return EMaterialProgramValueType::Float4;
		case EMaterialParameterType::Texture: return EMaterialProgramValueType::Texture2D;
		}
		return EMaterialProgramValueType::Float;
	}

	inline auto GetProgramTypeName(EMaterialProgramValueType Type) -> const char*
	{
		switch (Type)
		{
		case EMaterialProgramValueType::Float: return "Float";
		case EMaterialProgramValueType::Float2: return "Float2";
		case EMaterialProgramValueType::Float3: return "Float3";
		case EMaterialProgramValueType::Float4: return "Float4";
		case EMaterialProgramValueType::Texture2D: return "Texture2D";
		case EMaterialProgramValueType::TextureCube: return "TextureCube";
		case EMaterialProgramValueType::MaterialAttributes: return "Material Attributes";
		case EMaterialProgramValueType::StaticBool: return "Static Bool";
		}
		return "Unknown";
	}

	inline auto MakeParameterValue(
		EMaterialProgramValueType Type,
		const FMaterialProgramLiteral& Literal) -> FMaterialParameterValue
	{
		switch (Type)
		{
		case EMaterialProgramValueType::Float:
			return FMaterialParameterValue::MakeScalar(Literal.X);
		case EMaterialProgramValueType::Float2:
			return FMaterialParameterValue::MakeVector2({Literal.X, Literal.Y});
		case EMaterialProgramValueType::Float3:
			return FMaterialParameterValue::MakeVector(
				{Literal.X, Literal.Y, Literal.Z});
		case EMaterialProgramValueType::Float4:
			return FMaterialParameterValue::MakeVector4(
				{Literal.X, Literal.Y, Literal.Z, Literal.W});
		case EMaterialProgramValueType::Texture2D:
			return FMaterialParameterValue::MakeTexture(nullptr);
		case EMaterialProgramValueType::TextureCube: return FMaterialParameterValue::MakeTextureCube(nullptr);
		default: return {};
		}
	}

	inline auto GetParameterType(EMaterialProgramValueType Type) -> std::optional<EMaterialParameterType>
	{
		switch (Type)
		{
		case EMaterialProgramValueType::Float: return EMaterialParameterType::Scalar;
		case EMaterialProgramValueType::Float2: return EMaterialParameterType::Vector2;
		case EMaterialProgramValueType::Float3: return EMaterialParameterType::Vector;
		case EMaterialProgramValueType::Float4: return EMaterialParameterType::Vector4;
		case EMaterialProgramValueType::TextureCube:
		case EMaterialProgramValueType::Texture2D: return EMaterialParameterType::Texture;
		default: return std::nullopt;
		}
	}

	inline auto ReadParameterLiteral(const FMaterialParameterValue& Value) -> FMaterialProgramLiteral
	{
		switch (Value.GetType())
		{
		case EMaterialParameterType::Scalar: return {Value.GetScalar()};
		case EMaterialParameterType::Vector2:
			return {static_cast<float>(Value.GetVector2().x), static_cast<float>(Value.GetVector2().y)};
		case EMaterialParameterType::Vector:
			return {static_cast<float>(Value.GetVector().x), static_cast<float>(Value.GetVector().y),
				static_cast<float>(Value.GetVector().z)};
		case EMaterialParameterType::Vector4:
			return {static_cast<float>(Value.GetVector4().x), static_cast<float>(Value.GetVector4().y),
				static_cast<float>(Value.GetVector4().z), static_cast<float>(Value.GetVector4().w)};
		default: return {};
		}
	}
}
