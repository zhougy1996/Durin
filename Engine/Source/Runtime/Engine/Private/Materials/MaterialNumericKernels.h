#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialPreshader.h"

namespace Durin::MaterialNumeric
{
	using FLanes = std::array<float, 4>;

	enum class EShape : uint8
	{
		Invalid, Unary, Binary, Ternary, Blend, BinaryReduction, UnaryReduction, Vector3Pair, Reflect, DecodeNormal
	};

	// Lowering and admission agree on arithmetic shapes. Make and swizzle
	// carry their own component selections and are checked separately.
	constexpr auto UniformShape(EPreshaderOpcode Op) -> EShape
	{
		using enum EPreshaderOpcode;
		switch (Op)
		{
		case Add: case Subtract: case Multiply: case Minimum: case Maximum: return EShape::Binary;
		case Negate: case OneMinus: case Absolute: case Saturate: return EShape::Unary;
		case Lerp: return EShape::Blend;
		case Dot: return EShape::BinaryReduction;
		case Cross: return EShape::Vector3Pair;
		default: return EShape::Invalid;
		}
	}

	inline auto DotProduct(uint32 Width, const FLanes& X, const FLanes& Y) -> float
	{
		float Sum = 0.f;
		for (uint32 Lane = 0; Lane < Width; ++Lane) Sum += X[Lane] * Y[Lane];
		return Sum;
	}

	inline auto CrossProduct(const FLanes& X, const FLanes& Y) -> FLanes
	{
		return {X[1] * Y[2] - X[2] * Y[1], X[2] * Y[0] - X[0] * Y[2], X[0] * Y[1] - X[1] * Y[0]};
	}

	inline auto IsFinite(const FLanes& Value) -> bool
	{
		return std::ranges::all_of(Value, [](float V) { return std::isfinite(V); });
	}
}
