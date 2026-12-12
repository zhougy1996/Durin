#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpressionBuild.h"

namespace Durin::WaterMaterial
{
	using Op = MIR::EOperator;
	using Type = EMaterialProgramValueType;
	struct FWaveEmitter
	{
		MIR::FEmitter& Emitter;
		auto Add(MIR::FNode Node) -> uint32 { return Emitter.Emit(std::move(Node)); }
		auto Constant(float V) -> uint32 { return Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{V}}}); }
		auto Unary(Op Code, uint32 A, Type T = Type::Float) -> uint32 { return Add({.Instruction = MIR::FOperator{Code}, .ResultType = T, .Inputs = {A}}); }
		auto Binary(Op Code, uint32 A, uint32 B, Type T = Type::Float) -> uint32 { return Add({.Instruction = MIR::FOperator{Code}, .ResultType = T, .Inputs = {A, B}}); }
		auto Vector2(uint32 X, uint32 Y) -> uint32 { return Add({.Instruction = MIR::EComposite::MakeFloat2, .ResultType = Type::Float2, .Inputs = {X, Y}}); }
		auto Vector3(uint32 X, uint32 Y, uint32 Z) -> uint32 { return Add({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = Type::Float3, .Inputs = {X, Y, Z}}); }
		auto Channel(uint32 Vector, uint8 Index) -> uint32
		{
			return Add({.Instruction = MIR::FSwizzle{1, {Index}}, .Inputs = {Vector}});
		}
		auto Scale3(uint32 Vector, uint32 Scale) -> uint32
		{
			const auto Splat = Add({.Instruction = MIR::EComposite::Splat3, .ResultType = Type::Float3, .Inputs = {Scale}});
			return Binary(Op::Multiply, Vector, Splat, Type::Float3);
		}
	};
}
