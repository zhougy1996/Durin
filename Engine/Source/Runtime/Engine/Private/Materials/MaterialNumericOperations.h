#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialNumericOperator.h"
#include "Materials/MaterialPreshader.h"

namespace Durin::MaterialNumeric
{
	using FLanes = std::array<float, 4>;

	enum class EShape : uint8
	{
		Invalid, Unary, Binary, Ternary, Blend, BinaryReduction, UnaryReduction, Vector3Pair, Reflect, DecodeNormal
	};

	struct FOperation
	{
		EShape Shape;
		bool bFold = false;
	};

	// This bidirectional mapping is the arithmetic eligibility list.
	inline constexpr std::array UniformOperations{
		std::pair{EOperator::Add, EPreshaderOpcode::Add},
		std::pair{EOperator::Subtract, EPreshaderOpcode::Subtract},
		std::pair{EOperator::Multiply, EPreshaderOpcode::Multiply},
		std::pair{EOperator::Minimum, EPreshaderOpcode::Minimum},
		std::pair{EOperator::Maximum, EPreshaderOpcode::Maximum},
		std::pair{EOperator::Negate, EPreshaderOpcode::Negate},
		std::pair{EOperator::OneMinus, EPreshaderOpcode::OneMinus},
		std::pair{EOperator::Absolute, EPreshaderOpcode::Absolute},
		std::pair{EOperator::Saturate, EPreshaderOpcode::Saturate},
		std::pair{EOperator::Lerp, EPreshaderOpcode::Lerp},
		std::pair{EOperator::Dot, EPreshaderOpcode::Dot},
		std::pair{EOperator::Cross, EPreshaderOpcode::Cross},
	};

	constexpr auto UniformOpcode(EOperator Op) -> std::optional<EPreshaderOpcode>
	{
		for (const auto& [Operator, Opcode] : UniformOperations)
			if (Operator == Op) return Opcode;
		return {};
	}

	constexpr auto Arithmetic(EPreshaderOpcode Op) -> std::optional<EOperator>
	{
		for (const auto& [Operator, Opcode] : UniformOperations)
			if (Opcode == Op) return Operator;
		return {};
	}

	// Uniform eligibility is independent of the emitter's literal folding policy.
	// Same-width operands include explicit splats. Blend also accepts scalar alpha.
	constexpr auto Describe(EOperator Op) -> FOperation
	{
		using enum EOperator;
		switch (Op)
		{
		case Add: case Subtract: case Multiply: case Minimum: case Maximum:
			return {.Shape = EShape::Binary};
		case Negate: case OneMinus: case Absolute: case Saturate:
			return {.Shape = EShape::Unary};
		case Lerp: return {.Shape = EShape::Blend};
		case Dot: return {.Shape = EShape::BinaryReduction, .bFold = true};
		case Cross: return {.Shape = EShape::Vector3Pair, .bFold = true};
		case Length: return {.Shape = EShape::UnaryReduction, .bFold = true};
		case Distance: return {.Shape = EShape::BinaryReduction, .bFold = true};
		case Reflect: return {.Shape = EShape::Reflect, .bFold = true};
		case Pow: case Fmod: case Step: return {.Shape = EShape::Binary, .bFold = true};
		case Sqrt: case Exp: case Log: case Floor: case Ceil: case Round: case Frac: case Sign:
			return {.Shape = EShape::Unary, .bFold = true};
		case SmoothStep: return {.Shape = EShape::Ternary, .bFold = true};
		case Divide: return {.Shape = EShape::Binary};
		case Clamp: return {.Shape = EShape::Ternary};
		case Normalize: case Sine: case Cosine: return {.Shape = EShape::Unary};
		case BlendNormalsRNM: return {.Shape = EShape::Vector3Pair};
		case DecodeNormalRG: return {.Shape = EShape::DecodeNormal};
		}
		return {.Shape = EShape::Invalid};
	}

	// Validated float1..4 operands, with broadcasts expanded by the caller.
	// The caller owns diagnostics and decides whether a result may be published.
	inline auto Evaluate(EOperator Op, uint32 InputWidth, const FLanes& X,
		const FLanes& Y = {}, const FLanes& Z = {}) -> std::optional<FLanes>
	{
		if (InputWidth == 0 || InputWidth > 4) return {};
		const auto Dot = [&](const auto& Left, const auto& Right) {
			float Sum = 0.f;
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Sum += Left[Lane] * Right[Lane];
			return Sum;
		};
		FLanes Out{};
		switch (Op)
		{
		case EOperator::Dot: Out[0] = Dot(X, Y); break;
		case EOperator::Length: Out[0] = InputWidth == 1 ? std::abs(X[0]) : std::sqrt(Dot(X, X)); break;
		case EOperator::Distance:
		{
			auto Delta = X;
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Delta[Lane] -= Y[Lane];
			Out[0] = InputWidth == 1 ? std::abs(Delta[0]) : std::sqrt(Dot(Delta, Delta));
			break;
		}
		case EOperator::Cross:
			Out = {X[1] * Y[2] - X[2] * Y[1], X[2] * Y[0] - X[0] * Y[2], X[0] * Y[1] - X[1] * Y[0]};
			break;
		case EOperator::Reflect:
		{
			const float Scale = 2.f * Dot(Y, X);
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Out[Lane] = X[Lane] - Scale * Y[Lane];
			break;
		}
		default:
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane)
			{
				const float A = X[Lane], B = Y[Lane], C = Z[Lane];
				switch (Op)
				{
				case EOperator::Add: Out[Lane] = A + B; break;
				case EOperator::Subtract: Out[Lane] = A - B; break;
				case EOperator::Multiply: Out[Lane] = A * B; break;
				case EOperator::Minimum: Out[Lane] = std::min(A, B); break;
				case EOperator::Maximum: Out[Lane] = std::max(A, B); break;
				case EOperator::Negate: Out[Lane] = -A; break;
				case EOperator::OneMinus: Out[Lane] = 1.f - A; break;
				case EOperator::Absolute: Out[Lane] = std::abs(A); break;
				case EOperator::Saturate: Out[Lane] = std::clamp(A, 0.f, 1.f); break;
				case EOperator::Lerp: Out[Lane] = A + C * (B - A); break;
				case EOperator::Pow: Out[Lane] = A <= 2.980233e-8f ? 0.f : std::pow(A, B); break;
				case EOperator::Sqrt: Out[Lane] = std::sqrt(A); break;
				case EOperator::Exp: Out[Lane] = std::exp(A); break;
				case EOperator::Log: Out[Lane] = std::log(A); break;
				case EOperator::Floor: Out[Lane] = std::floor(A); break;
				case EOperator::Ceil: Out[Lane] = std::ceil(A); break;
				case EOperator::Round: Out[Lane] = std::floor(A + .5f); break;
				case EOperator::Frac: Out[Lane] = A - std::floor(A); break;
				case EOperator::Fmod: Out[Lane] = std::fmod(A, B); break;
				case EOperator::Step: Out[Lane] = A <= B ? 1.f : 0.f; break;
				case EOperator::SmoothStep:
				{
					const float T = std::clamp((C - A) / (B - A), 0.f, 1.f);
					Out[Lane] = T * T * (3.f - 2.f * T);
					break;
				}
				case EOperator::Sign: Out[Lane] = A > 0.f ? 1.f : A < 0.f ? -1.f : 0.f; break;
				default: return {};
				}
			}
		}
		if (!std::ranges::all_of(Out, [](float V) { return std::isfinite(V); })) return {};
		return Out;
	}
}
