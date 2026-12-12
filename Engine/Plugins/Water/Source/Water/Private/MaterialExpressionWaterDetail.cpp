#include "MaterialExpressionWaterDetail.h"
#include "WaterWaveEmitter.h"

namespace Durin
{
	using namespace WaterMaterial;

	namespace
	{
		auto WorldUV(FWaveEmitter& W, uint32 Period) -> std::pair<uint32, uint32>
		{
			const auto Position = W.Add({.Instruction = MIR::EExternal::WorldPosition, .ResultType = Type::Float3});
			const auto High = W.Add({.Instruction = MIR::EExternal::ViewOriginHigh, .ResultType = Type::Float3});
			const auto Low = W.Add({.Instruction = MIR::EExternal::ViewOriginLow, .ResultType = Type::Float3});
			const auto Axis = [&](uint8 I) {
				// Wrap only the uniform origin. Continuous pixel coordinates preserve mip gradients.
				const auto Origin = W.Binary(Op::Fmod, W.Channel(High, I), Period);
				const auto Relative = W.Binary(Op::Add, W.Channel(Low, I), W.Channel(Position, I));
				return W.Binary(Op::Divide, W.Binary(Op::Add, Origin, Relative), Period);
			};
			return {Axis(0), Axis(1)};
		}

		auto SampleNormal(FWaveEmitter& W, uint32 Resource, uint32 UV) -> uint32
		{
			const auto Sampled = W.Add({.Instruction = MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D},
				.ResultType = Type::Float4, .Inputs = {Resource, UV}});
			const auto RG = W.Add({.Instruction = MIR::FSwizzle{2, {0, 1}}, .ResultType = Type::Float2, .Inputs = {Sampled}});
			return W.Unary(Op::DecodeNormalRG, RG, Type::Float3);
		}

		auto FlowDirection(FWaveEmitter& W) -> uint32
		{
			return W.Add({.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2, .Inputs = {W.Constant(3)}});
		}

		auto OceanOrLakeWeight(FWaveEmitter& W, uint32 Flow) -> uint32
		{
			const auto One = W.Constant(1);
			// Water Zone stores flow in UV3 and the mouth's ocean contribution in vertex red.
			const auto River = W.Binary(Op::Step, W.Constant(.01f), W.Binary(Op::Dot, Flow, Flow));
			const auto Color = W.Add({.Instruction = MIR::EExternal::VertexColor, .ResultType = Type::Float4});
			return W.Add({.Instruction = MIR::FOperator{Op::Lerp},
				.Inputs = {W.Channel(Color, 0), W.Binary(Op::Subtract, One, River), W.Channel(Color, 3)}});
		}

		auto TangentNormal(FWaveEmitter& W, uint32 Slope, uint32 Mask) -> uint32
		{
			using Space = EMaterialCoordinateSpace;
			const auto Tangent = W.Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformDirection, {Space::World, Space::Tangent}},
				.ResultType = Type::Float3, .Inputs = {W.Scale3(Slope, Mask)}});
			const auto Normal = W.Vector3(W.Channel(Tangent, 0), W.Channel(Tangent, 1), W.Constant(1));
			return W.Unary(Op::Normalize, Normal, Type::Float3);
		}
	}

	auto DMaterialExpressionWaterFourWay::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		static const FMaterialExpressionInputInfo Pins[]{
			{"Normal Texture", Type::Texture2D}, {"Repeat (m)", Type::Float},
			{"Speed (tiles/s)", Type::Float}, {"Strength", Type::Float}};
		return Index >= 0 && size_t(Index) < std::size(Pins) ? Pins[Index] : FMaterialExpressionInputInfo{};
	}

	auto DMaterialExpressionWaterFourWay::Build(MIR::FEmitter& Emitter) const -> void
	{
		FWaveEmitter W{Emitter};
		const auto Resource = Emitter.ResolveIndex(Texture);
		const auto Period = W.Binary(Op::Maximum, Emitter.InputDefaultFloat(RepeatMeters, 4.5f), W.Constant(.01f));
		const auto Time = W.Add({.Instruction = MIR::EExternal::Time});
		const auto Travel = W.Binary(Op::Multiply, Time, Emitter.InputDefaultFloat(Speed, .043f));
		const auto [U, V] = WorldUV(W, Period);
		const auto Sample = [&](float X, float Y, float Phase) {
			const auto Offset = W.Binary(Op::Add, W.Binary(Op::Multiply, Travel, W.Constant(X)), W.Constant(Phase));
			const auto UV = W.Vector2(W.Binary(Op::Add, U, W.Unary(Op::Frac, Offset)),
				W.Binary(Op::Add, V, W.Unary(Op::Frac, W.Binary(Op::Multiply, Travel, W.Constant(Y)))));
			return SampleNormal(W, Resource, UV);
		};
		// Stagger phases and rates so opposite samples do not periodically line up.
		const auto A = Sample(1.f, 1.f, 0.f);
		const auto B = Sample(-.83f, -.83f, .37f);
		const auto C = Sample(-1.13f, 1.13f, .61f);
		const auto D = Sample(.91f, -.91f, .19f);
		const auto Sum = W.Binary(Op::Add, W.Binary(Op::Add, A, B, Type::Float3),
			W.Binary(Op::Add, C, D, Type::Float3), Type::Float3);
		const auto Mean = W.Binary(Op::Multiply, W.Constant(.25f), Emitter.InputDefaultFloat(Strength, .21f));
		Emitter.Output(0, W.Scale3(W.Vector3(W.Channel(Sum, 0), W.Channel(Sum, 1), W.Constant(0)), Mean));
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

	auto DMaterialExpressionWaterRiverFlow::Build(MIR::FEmitter& Emitter) const -> void
	{
		FWaveEmitter W{Emitter};
		const auto Zero = W.Constant(0), One = W.Constant(1), Half = W.Constant(.5f);
		const auto Add = [&](uint32 A, uint32 B) { return W.Binary(Op::Add, A, B); };
		const auto Sub = [&](uint32 A, uint32 B) { return W.Binary(Op::Subtract, A, B); };
		const auto Mul = [&](uint32 A, uint32 B) { return W.Binary(Op::Multiply, A, B); };
		const auto Positive = [&](const FMaterialExpressionInput& Input, float Default) {
			return W.Binary(Op::Maximum, Emitter.InputDefaultFloat(Input, Default), W.Constant(.01f));
		};
		const auto Resource = Emitter.ResolveIndex(Texture);
		const auto Repeat = Positive(RepeatMeters, 6.f);
		const auto Cycle = Positive(CycleSeconds, 2.3f);
		const auto [U, V] = WorldUV(W, Repeat);

		// UV3 encodes a unit horizontal displacement lifted onto the sloping river bed.
		// Transform back before applying the speed in meters per second to world XY.
		using Space = EMaterialCoordinateSpace;
		const auto Flow = FlowDirection(W);
		const auto Direction = W.Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformDirection, {Space::Tangent, Space::World}},
			.ResultType = Type::Float3, .Inputs = {W.Vector3(W.Channel(Flow, 0), W.Channel(Flow, 1), Zero)}});
		const auto Data = W.Add({.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2, .Inputs = {W.Constant(2)}});
		const auto Speed = W.Binary(Op::Maximum, Zero, W.Channel(Data, 1));
		const auto Travel = W.Binary(Op::Divide, Mul(Speed, Cycle), Repeat);

		// Smooth domain-warped phase noise. Both axes repeat at integral cycles so
		// wrapping the large-world origin cannot introduce a phase discontinuity.
		const auto [X, Y] = WorldUV(W, Positive(NoiseScale, 9.f));
		const auto Tau = W.Constant(6.28318530718f);
		const auto Sin = [&](uint32 A) { return W.Unary(Op::Sine, A); };
		const auto A = Mul(Tau, X), B = Mul(Tau, Y);
		const auto Noise = Mul(Half, Add(Sin(Add(A, Sin(B))), Sin(Sub(B, Sin(Add(A, B))))));
		const auto Time = W.Add({.Instruction = MIR::EExternal::Time});
		const auto Clock = Mul(Time, Emitter.InputDefaultFloat(SpeedMultiplier, 1.f));
		const auto Phase = Add(W.Binary(Op::Divide, Clock, Cycle), Mul(Noise, Emitter.InputDefaultFloat(NoiseAmount, .32f)));
		const auto First = W.Unary(Op::Frac, Phase);
		const auto Second = W.Unary(Op::Frac, Add(First, Half));
		const auto Sample = [&](uint32 T) {
			const auto Offset = Mul(Sub(T, Half), Travel);
			const auto UV = W.Vector2(Sub(U, Mul(W.Channel(Direction, 0), Offset)),
				Sub(V, Mul(W.Channel(Direction, 1), Offset)));
			return SampleNormal(W, Resource, UV);
		};
		// Each lookup wraps at zero contribution. Smooth the triangular crossfade
		// to keep the rate of change continuous through both resets.
		const auto Edge = W.Unary(Op::Absolute, Sub(Add(First, First), One));
		const auto Blend = W.Add({.Instruction = MIR::FOperator{Op::SmoothStep}, .Inputs = {Zero, One, Edge}});
		const auto Normal = W.Add({.Instruction = MIR::FOperator{Op::Lerp}, .ResultType = Type::Float3,
			.Inputs = {Sample(First), Sample(Second), Blend}});
		const auto Slope = W.Vector3(W.Channel(Normal, 0), W.Channel(Normal, 1), Zero);
		const auto Response = W.Unary(Op::Saturate, W.Binary(Op::Divide, Speed, Positive(FullStrengthSpeed, 1.6f)));
		const auto Amplitude = Mul(Emitter.InputDefaultFloat(Strength, .17f), W.Unary(Op::Sqrt, Response));
		const auto River = Sub(One, OceanOrLakeWeight(W, Flow));
		Emitter.Output(0, TangentNormal(W, Slope, Mul(River, Amplitude)));
	}

	auto DMaterialExpressionWaterDetailBlend::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		static const FMaterialExpressionInputInfo Pins[]{
			{"Near Slope", Type::Float3}, {"Far Slope", Type::Float3},
			{"Start (m)", Type::Float}, {"Length (m)", Type::Float},
			{"Fresnel Power", Type::Float}, {"Grazing Strength", Type::Float}};
		return Index >= 0 && size_t(Index) < std::size(Pins) ? Pins[Index] : FMaterialExpressionInputInfo{};
	}

	auto DMaterialExpressionWaterDetailBlend::Build(MIR::FEmitter& Emitter) const -> void
	{
		FWaveEmitter W{Emitter};
		const auto One = W.Constant(1);
		const auto Position = W.Add({.Instruction = MIR::EExternal::WorldPosition, .ResultType = Type::Float3});
		const auto Camera = W.Add({.Instruction = MIR::EExternal::CameraPosition, .ResultType = Type::Float3});
		const auto Distance = W.Unary(Op::Length, W.Binary(Op::Subtract, Position, Camera, Type::Float3));
		const auto Start = Emitter.InputDefaultFloat(StartMeters, 16.f);
		const auto Length = W.Binary(Op::Maximum, W.Constant(.01f), Emitter.InputDefaultFloat(LengthMeters, 44.f));
		const auto Weight = W.Add({.Instruction = MIR::FOperator{Op::SmoothStep},
			.Inputs = {Start, W.Binary(Op::Add, Start, Length), Distance}});
		const auto View = W.Add({.Instruction = MIR::EExternal::CameraVector, .ResultType = Type::Float3});
		const auto Facing = W.Unary(Op::Saturate, W.Unary(Op::Absolute, W.Channel(View, 2)));
		const auto Power = W.Binary(Op::Maximum, W.Constant(.01f), Emitter.InputDefaultFloat(FresnelPower, 4.f));
		const auto Fresnel = W.Binary(Op::Pow, W.Binary(Op::Subtract, One, Facing), Power);
		const auto FarScale = W.Add({.Instruction = MIR::FOperator{Op::Lerp},
			.Inputs = {One, Emitter.InputDefaultFloat(GrazingStrength, .55f), Fresnel}});
		const auto ReadSlope = [&](const FMaterialExpressionInput& Input) {
			if (Input.IsConnected())
			{
				const auto Value = Emitter.ResolveIndex(Input);
				if (Value != MIR::InvalidIndex && Emitter.GetNode(Value).ResultType != Type::Float3)
					Emitter.Fail("Water slope must be a float3.");
				return Value;
			}
			if (Input.OutputIndex != 0) Emitter.Fail("Disconnected water slope has an output selector.");
			const auto Zero = W.Constant(0);
			return W.Vector3(Zero, Zero, Zero);
		};
		const auto Far = W.Scale3(ReadSlope(FarSlope), FarScale);
		const auto Slope = W.Add({.Instruction = MIR::FOperator{Op::Lerp}, .ResultType = Type::Float3,
			.Inputs = {ReadSlope(NearSlope), Far, Weight}});

		Emitter.Output(0, TangentNormal(W, Slope, OceanOrLakeWeight(W, FlowDirection(W))));
	}
}
