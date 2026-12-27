#include "MaterialExpressionWaterDetail.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpressionBuild.h"
#include "WaterMaterialInputs.h"
#endif

namespace Durin
{
	using Type = EMaterialProgramValueType;

	auto DMaterialExpressionWaterFourWay::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		static const FMaterialExpressionInputInfo Pins[]{
			{"Normal Texture", Type::Texture2D}, {"Repeat (m)", Type::Float},
			{"Speed (tiles/s)", Type::Float}, {"Strength", Type::Float}};
		return Index >= 0 && size_t(Index) < std::size(Pins) ? Pins[Index] : FMaterialExpressionInputInfo{};
	}

	auto DMaterialExpressionWaterRiverFlow::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		static const FMaterialExpressionInputInfo Pins[]{
			{"Normal Texture", Type::Texture2D}, {"Repeat (m)", Type::Float},
			{"Cycle (s)", Type::Float}, {"Strength", Type::Float},
			{"Speed Multiplier", Type::Float}, {"Full Strength Speed (m/s)", Type::Float},
			{"Noise Scale (m)", Type::Float}, {"Noise Amount", Type::Float}};
		return Index >= 0 && size_t(Index) < std::size(Pins) ? Pins[Index] : FMaterialExpressionInputInfo{};
	}

	auto DMaterialExpressionWaterDetailBlend::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		static const FMaterialExpressionInputInfo Pins[]{
			{"Near Slope", Type::Float3}, {"Far Slope", Type::Float3},
			{"Start (m)", Type::Float}, {"Length (m)", Type::Float},
			{"Fresnel Power", Type::Float}, {"Grazing Strength", Type::Float}};
		return Index >= 0 && size_t(Index) < std::size(Pins) ? Pins[Index] : FMaterialExpressionInputInfo{};
	}

#if DURIN_WITH_EDITOR
	using Op = MIR::EOperator;

	namespace
	{
		auto ReadScalar(MIR::FEmitter& E, const FMaterialExpressionInput& Input, float Default) -> MIR::FValueRef
		{
			const auto Value = E.InputDefaultFloat(Input, Default);
			if (Value && Value->ResultType != Type::Float)
				E.Fail("Water detail input must be a scalar.");
			return Value;
		}

		auto WorldUV(MIR::FEmitter& E, MIR::FValueRef Period) -> std::pair<MIR::FValueRef, MIR::FValueRef>
		{
			const auto Position = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::WorldPosition});
			const auto High = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::ViewOriginHigh});
			const auto Low = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::ViewOriginLow});
			const auto Axis = [&](uint8 I) {
				// The low part can span multiple tiles at large origins. Reduce both
				// parts before adding continuous pixel coordinates to preserve mip gradients.
				const auto HighPhase = E.BinaryArithmetic(Op::Fmod, E.Channel(High, I), Period);
				const auto Phase = E.BinaryArithmetic(Op::Fmod, E.Add(HighPhase, E.Channel(Low, I)), Period);
				return E.Divide(E.Add(Phase, E.Channel(Position, I)), Period);
			};
			return {Axis(0), Axis(1)};
		}

		auto SampleNormal(MIR::FEmitter& E, MIR::FValueRef Resource, MIR::FValueRef UV) -> MIR::FValueRef
		{
			const auto Sampled = E.Emit(MIR::FTextureRead{Type::Float4, EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D}, {Resource, UV});
			const auto RG = E.ValidCast(Sampled, Type::Float2);
			return E.UnaryArithmetic(Op::DecodeNormalRG, RG);
		}

		auto OceanOrLakeWeight(MIR::FEmitter& E, MIR::FValueRef Flow) -> MIR::FValueRef
		{
			const auto One = E.Constant(1);
			const auto River = E.BinaryArithmetic(Op::Step, E.Constant(.01f), E.BinaryArithmetic(Op::Dot, Flow, Flow));
			const WaterMaterialInputs::FMouth Mouth(E);
			return E.LerpWithScalarWeight(Mouth.OceanWeight(), E.Subtract(One, River), Mouth.OutsideMask());
		}

		auto TangentNormal(MIR::FEmitter& E, MIR::FValueRef Slope, MIR::FValueRef Mask) -> MIR::FValueRef
		{
			using Space = EMaterialCoordinateSpace;
			const auto Masked = E.Multiply(Slope, E.ValidCast(Mask, Type::Float3));
			const auto Tangent = E.TransformDirection(Masked, Space::World, Space::Tangent);
			const auto Normal = E.Vector3(E.Channel(Tangent, 0), E.Channel(Tangent, 1), E.Constant(1));
			return E.UnaryArithmetic(Op::Normalize, Normal);
		}
	}

	auto DMaterialExpressionWaterFourWay::Build(MIR::FEmitter& E) const -> void
	{
		const auto Resource = E.ResolveValue(Texture);
		const auto Period = E.BinaryArithmetic(Op::Maximum, ReadScalar(E, RepeatMeters, 4.5f), E.Constant(.01f));
		const auto Time = E.Emit(MIR::FExternal{EMaterialProgramValueType::Float, MIR::EExternal::Time});
		const auto Travel = E.Multiply(Time, ReadScalar(E, Speed, .043f));
		const auto [U, V] = WorldUV(E, Period);
		const auto Sample = [&](float X, float Y, float Phase) {
			const auto Offset = E.Add(E.Multiply(Travel, E.Constant(X)), E.Constant(Phase));
			const auto UV = E.Vector2(E.Add(U, E.UnaryArithmetic(Op::Frac, Offset)),
				E.Add(V, E.UnaryArithmetic(Op::Frac, E.Multiply(Travel, E.Constant(Y)))));
			return SampleNormal(E, Resource, UV);
		};
		// Stagger phases and rates so opposite samples do not periodically line up.
		const auto A = Sample(1.f, 1.f, 0.f);
		const auto B = Sample(-.83f, -.83f, .37f);
		const auto C = Sample(-1.13f, 1.13f, .61f);
		const auto D = Sample(.91f, -.91f, .19f);
		const auto Sum = E.Add(E.Add(A, B), E.Add(C, D));
		const auto Mean = E.Multiply(E.Constant(.25f), ReadScalar(E, Strength, .21f));
		const auto Slope = E.Vector3(E.Channel(Sum, 0), E.Channel(Sum, 1), E.Constant(0));
		E.Output(0, E.Multiply(Slope, E.ValidCast(Mean, Type::Float3)));
	}

	auto DMaterialExpressionWaterRiverFlow::Build(MIR::FEmitter& E) const -> void
	{
		const auto Zero = E.Constant(0), One = E.Constant(1), Half = E.Constant(.5f);
		const auto Positive = [&](const FMaterialExpressionInput& Input, float Default) {
			return E.BinaryArithmetic(Op::Maximum, ReadScalar(E, Input, Default), E.Constant(.01f));
		};
		const auto Resource = E.ResolveValue(Texture);
		const auto Repeat = Positive(RepeatMeters, 6.f);
		const auto Cycle = Positive(CycleSeconds, 2.3f);
		const auto [U, V] = WorldUV(E, Repeat);

		// Flow encodes a unit horizontal displacement lifted onto the sloping river bed.
		// Transform back before applying the speed in meters per second to world XY.
		using Space = EMaterialCoordinateSpace;
		const auto Flow = WaterMaterialInputs::ReadTangentFlow(E);
		const auto Direction = E.TransformDirection(E.Vector3(E.Channel(Flow, 0), E.Channel(Flow, 1), Zero), Space::Tangent, Space::World);
		const auto Speed = E.BinaryArithmetic(Op::Maximum, Zero, WaterMaterialInputs::ReadRiverSpeed(E));
		const auto Travel = E.Divide(E.Multiply(Speed, Cycle), Repeat);

		// Smooth domain-warped phase noise. Both axes repeat at integral cycles so
		// wrapping the large-world origin cannot introduce a phase discontinuity.
		const auto [X, Y] = WorldUV(E, Positive(NoiseScale, 9.f));
		const auto Tau = E.Constant(6.28318530718f);
		const auto Sin = [&](MIR::FValueRef A) { return E.UnaryArithmetic(Op::Sine, A); };
		const auto A = E.Multiply(Tau, X), B = E.Multiply(Tau, Y);
		const auto Noise = E.Multiply(Half, E.Add(Sin(E.Add(A, Sin(B))), Sin(E.Subtract(B, Sin(E.Add(A, B))))));
		const auto Time = E.Emit(MIR::FExternal{EMaterialProgramValueType::Float, MIR::EExternal::Time});
		const auto Clock = E.Multiply(Time, ReadScalar(E, SpeedMultiplier, 1.f));
		const auto Phase = E.Add(E.Divide(Clock, Cycle), E.Multiply(Noise, ReadScalar(E, NoiseAmount, .32f)));
		const auto First = E.UnaryArithmetic(Op::Frac, Phase);
		const auto Second = E.UnaryArithmetic(Op::Frac, E.Add(First, Half));
		const auto Sample = [&](MIR::FValueRef T) {
			const auto Offset = E.Multiply(E.Subtract(T, Half), Travel);
			const auto UV = E.Vector2(E.Subtract(U, E.Multiply(E.Channel(Direction, 0), Offset)),
				E.Subtract(V, E.Multiply(E.Channel(Direction, 1), Offset)));
			return SampleNormal(E, Resource, UV);
		};
		// Each lookup wraps at zero contribution. Smooth the triangular crossfade
		// to keep the rate of change continuous through both resets.
		const auto Edge = E.UnaryArithmetic(Op::Absolute, E.Subtract(E.Add(First, First), One));
		const auto Blend = E.TernaryArithmetic(Op::SmoothStep, Zero, One, Edge);
		const auto Normal = E.LerpWithScalarWeight(Sample(First), Sample(Second), Blend);
		const auto Slope = E.Vector3(E.Channel(Normal, 0), E.Channel(Normal, 1), Zero);
		const auto Response = E.UnaryArithmetic(Op::Saturate, E.Divide(Speed, Positive(FullStrengthSpeed, 1.6f)));
		const auto Amplitude = E.Multiply(ReadScalar(E, Strength, .17f), E.UnaryArithmetic(Op::Sqrt, Response));
		const auto River = E.Subtract(One, OceanOrLakeWeight(E, Flow));
		E.Output(0, TangentNormal(E, Slope, E.Multiply(River, Amplitude)));
	}

	auto DMaterialExpressionWaterDetailBlend::Build(MIR::FEmitter& E) const -> void
	{
		const auto One = E.Constant(1);
		const auto Position = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::WorldPosition});
		const auto Camera = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::CameraPosition});
		const auto Distance = E.UnaryArithmetic(Op::Length, E.Subtract(Position, Camera));
		const auto Start = ReadScalar(E, StartMeters, 16.f);
		const auto Length = E.BinaryArithmetic(Op::Maximum, E.Constant(.01f), ReadScalar(E, LengthMeters, 44.f));
		const auto Weight = E.TernaryArithmetic(Op::SmoothStep, Start, E.Add(Start, Length), Distance);
		const auto View = E.Emit(MIR::FExternal{Type::Float3, MIR::EExternal::CameraVector});
		const auto Facing = E.UnaryArithmetic(Op::Saturate, E.UnaryArithmetic(Op::Absolute, E.Channel(View, 2)));
		const auto Power = E.BinaryArithmetic(Op::Maximum, E.Constant(.01f), ReadScalar(E, FresnelPower, 4.f));
		const auto Fresnel = E.BinaryArithmetic(Op::Pow, E.Subtract(One, Facing), Power);
		const auto FarScale = E.LerpWithScalarWeight(One, ReadScalar(E, GrazingStrength, .55f), Fresnel);
		const auto ReadSlope = [&](const FMaterialExpressionInput& Input) {
			if (Input.IsConnected())
			{
				const auto Value = E.ResolveValue(Input);
				if (Value && Value->ResultType != Type::Float3)
					E.Fail("Water slope must be a float3.");
				return Value;
			}
			if (Input.OutputIndex != 0) E.Fail("Disconnected water slope has an output selector.");
			const auto Zero = E.Constant(0);
			return E.Vector3(Zero, Zero, Zero);
		};
		const auto Far = E.Multiply(ReadSlope(FarSlope), E.ValidCast(FarScale, Type::Float3));
		const auto Slope = E.LerpWithScalarWeight(ReadSlope(NearSlope), Far, Weight);

		const auto Flow = WaterMaterialInputs::ReadTangentFlow(E);
		E.Output(0, TangentNormal(E, Slope, OceanOrLakeWeight(E, Flow)));
	}
#endif
}
