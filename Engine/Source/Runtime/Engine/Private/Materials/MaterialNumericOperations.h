#pragma once

#include "MaterialNumericKernels.h"
#include "Materials/MaterialNumericOperator.h"

namespace Durin::MaterialNumeric
{
	struct FOperation
	{
		EShape Shape;
		bool bFold = false;
		std::optional<EPreshaderOpcode> UniformOpcode;
	};

	// Folding and uniform lowering are independent MIR policies.
	constexpr auto Describe(EOperator Op) -> FOperation
	{
		const auto Uniform = [](EPreshaderOpcode Code, bool Fold = false) -> FOperation {
			return {UniformShape(Code), Fold, Code};
		};
		using enum EOperator;
		switch (Op)
		{
		case Add: return Uniform(EPreshaderOpcode::Add);
		case Subtract: return Uniform(EPreshaderOpcode::Subtract);
		case Multiply: return Uniform(EPreshaderOpcode::Multiply);
		case Minimum: return Uniform(EPreshaderOpcode::Minimum);
		case Maximum: return Uniform(EPreshaderOpcode::Maximum);
		case Negate: return Uniform(EPreshaderOpcode::Negate);
		case OneMinus: return Uniform(EPreshaderOpcode::OneMinus);
		case Absolute: return Uniform(EPreshaderOpcode::Absolute);
		case Saturate: return Uniform(EPreshaderOpcode::Saturate);
		case Lerp: return Uniform(EPreshaderOpcode::Lerp);
		case Dot: return Uniform(EPreshaderOpcode::Dot, true);
		case Cross: return Uniform(EPreshaderOpcode::Cross, true);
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

	// Only called for foldable MIR operations with validated, expanded operands.
	inline auto FoldLiteral(EOperator Op, uint32 InputWidth, const FLanes& X,
		const FLanes& Y = {}, const FLanes& Z = {}) -> std::optional<FLanes>
	{
		if (InputWidth == 0 || InputWidth > 4) return {};
		FLanes Out{};
		switch (Op)
		{
		case EOperator::Dot: Out[0] = DotProduct(InputWidth, X, Y); break;
		case EOperator::Length: Out[0] = InputWidth == 1 ? std::abs(X[0]) : std::sqrt(DotProduct(InputWidth, X, X)); break;
		case EOperator::Distance:
		{
			auto Delta = X;
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Delta[Lane] -= Y[Lane];
			Out[0] = InputWidth == 1 ? std::abs(Delta[0]) : std::sqrt(DotProduct(InputWidth, Delta, Delta));
			break;
		}
		case EOperator::Cross: Out = CrossProduct(X, Y); break;
		case EOperator::Reflect:
		{
			const float Scale = 2.f * DotProduct(InputWidth, Y, X);
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane) Out[Lane] = X[Lane] - Scale * Y[Lane];
			break;
		}
		default:
			for (uint32 Lane = 0; Lane < InputWidth; ++Lane)
			{
				const float A = X[Lane], B = Y[Lane], C = Z[Lane];
				switch (Op)
				{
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
		if (!IsFinite(Out)) return {};
		return Out;
	}
}
