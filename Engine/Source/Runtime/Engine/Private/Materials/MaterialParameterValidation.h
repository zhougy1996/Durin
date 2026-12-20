#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialCompiledLayout.h"

namespace Durin::Private
{
	inline auto FitsMaterialFloat(double Value) -> bool
	{
		return std::abs(Value) <= std::numeric_limits<float>::max();
	}

	// Parameter sets store Vector4 at shader precision. Keep invalid components
	// intact so evaluation can reject them without an out-of-range conversion.
	inline void NormalizeMaterialVector(FMaterialParameterValue& Value)
	{
		if (Value.GetType() != EMaterialParameterType::Vector4) return;
		auto& Vector = Value.GetVector4();
		for (uint32 Index = 0; Index < 4; ++Index)
			if (FitsMaterialFloat(Vector[Index])) Vector[Index] = static_cast<float>(Vector[Index]);
	}

	// Zero components means the value cannot be encoded in this uniform field.
	inline auto PackMaterialUniform(const FMaterialRenderField& Field, const FMaterialParameterValue& Value,
		std::array<float, 4>& Packed) -> uint32
	{
		FVector4 Vector(0);
		EMaterialRenderValueType Type = EMaterialRenderValueType::Scalar;
		uint32 Components = 1;
		switch (Value.GetType()) {
		case EMaterialParameterType::Scalar: Vector.x = Value.GetScalar(); break;
		case EMaterialParameterType::Vector2: Type = EMaterialRenderValueType::Vector2; Components = 2; Vector = FVector4(Value.GetVector2(), 0, 0); break;
		case EMaterialParameterType::Vector: Type = EMaterialRenderValueType::Vector3; Components = 3; Vector = FVector4(Value.GetVector(), 0); break;
		case EMaterialParameterType::Vector4: Type = EMaterialRenderValueType::Vector4; Components = 4; Vector = Value.GetVector4(); break;
		default: return 0;
		}
		if (Field.Storage != EMaterialRenderFieldStorage::Uniform || Field.Type != Type) return 0;
		for (uint32 Index = 0; Index < Components; ++Index)
		{
			if (!FitsMaterialFloat(Vector[Index])) return 0;
			Packed[Index] = static_cast<float>(Vector[Index]);
		}
		return Components;
	}

	template <typename TRange>
	auto IsFiniteMaterialComponents(const TRange& Components) -> bool
	{
		return std::ranges::all_of(Components, [](auto Component) {
			return std::isfinite(Component);
		});
	}

	inline auto IsAuthoringMaterialParameterValue(const FMaterialParameterValue& Value) -> bool
	{
		return Value.GetType() != EMaterialParameterType::Texture || (!Value.GetTexture().TextureReference && Value.GetTexture().IsValid());
	}

	inline auto IsFiniteMaterialParameterValue(const FMaterialParameterValue& Value) -> bool
	{
		switch (Value.GetType())
		{
		case EMaterialParameterType::Scalar:
			return IsFiniteMaterialComponents(std::array{Value.GetScalar()});
		case EMaterialParameterType::Vector2:
			return IsFiniteMaterialComponents(std::array{Value.GetVector2().x, Value.GetVector2().y});
		case EMaterialParameterType::Vector:
			return IsFiniteMaterialComponents(std::array{Value.GetVector().x, Value.GetVector().y, Value.GetVector().z});
		case EMaterialParameterType::Vector4:
			return IsFiniteMaterialComponents(std::array{Value.GetVector4().x, Value.GetVector4().y,
				Value.GetVector4().z, Value.GetVector4().w});
		case EMaterialParameterType::Texture:
			return true;
		}
		return false;
	}
}
