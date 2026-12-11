#include "MaterialExpressionGerstnerWaves.h"

#include "Materials/MaterialExpressionBuild.h"
#include "WaterMouth.h"
#include "WaterWaveTypes.h"

namespace Durin
{
	auto DMaterialExpressionGerstnerWaves::GetCreationName() const -> std::string_view { return "Evaluate Gerstner Waves"; }
	auto DMaterialExpressionGerstnerWaves::GetCreationDescription() const -> std::string_view { return "Evaluates water displacement and tangent-space normals."; }
	auto DMaterialExpressionGerstnerWaves::GetMenuCategory() const -> std::string_view { return "Water"; }
	auto DMaterialExpressionGerstnerWaves::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return Index == 0 ? FMaterialExpressionInputInfo{"Detail Normal", EMaterialProgramValueType::Texture2D}
			: FMaterialExpressionInputInfo{};
	}

	namespace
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
		};
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionGerstnerWaves::GetOutputs() const -> std::span<const FMaterialExpressionOutput>
	{
		static constexpr FMaterialExpressionOutput Outputs[]{
			{"World Displacement", Type::Float3}, {"Tangent Normal", Type::Float3}};
		return Outputs;
	}
#endif

	auto DMaterialExpressionGerstnerWaves::Build(MIR::FEmitter& Emitter) const -> void
	{
		FWaveEmitter Wave{Emitter};
		const auto Zero = Wave.Constant(0), One = Wave.Constant(1);
		const auto UV = [&](uint32 Index) {
			return Wave.Add({.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2,
				.Inputs = {Wave.Constant(float(Index))}});
		};
		const auto Channel = [&](uint32 Vector, uint8 Index) {
			return Wave.Add({.Instruction = MIR::FSwizzle{1, {Index}}, .Inputs = {Vector}});
		};
		const auto Coordinates = UV(0);
		const auto X = Channel(Coordinates, 0), Y = Channel(Coordinates, 1);
		const auto SteepnessAndTravelTime = UV(1);
		const auto Steepness = Channel(SteepnessAndTravelTime, 0);
		const auto Time = Wave.Add({.Instruction = MIR::EExternal::Time});
		const auto Gravity = Wave.Constant(9.81f);
		const auto Tau = Wave.Constant(6.28318530718f);
		const auto Mul = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Multiply, A, B); };
		const auto Add = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Add, A, B); };
		const auto Sub = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Subtract, A, B); };
		const auto Scale3 = [&](uint32 Vector, uint32 Scale) {
			const auto Splat = Wave.Add({.Instruction = MIR::EComposite::Splat3, .ResultType = Type::Float3, .Inputs = {Scale}});
			return Wave.Binary(Op::Multiply, Vector, Splat, Type::Float3);
		};
		using FTerms = std::array<uint32, MaxWaterWaves>;
		const auto Sum = [&](FTerms Values) {
			for (size_t Count = Values.size(); Count > 1; Count /= 2)
				for (size_t I = 0; I < Count / 2; ++I) Values[I] = Add(Values[I * 2], Values[I * 2 + 1]);
			return Values.front();
		};
		struct FWaveTerms
		{
			uint32 X, Y, Amplitude, HorizontalAmplitude, CorrectionXFactor, CorrectionYFactor, K, PhaseCoefficients;
		};
		std::array<FWaveTerms, MaxWaterWaves> Terms;
		for (uint32 I = 0; I < Terms.size(); ++I)
		{
			const bool bPrimitive = I < PrimitiveWaterWaves;
			const uint32 Slot = (I % PrimitiveWaterWaves) * WaterWaveDataStride;
			const auto Read = [&](uint32 Lane) {
				return Wave.Add({.Instruction = MIR::FCustomDataRead{Slot + Lane, bPrimitive
					? MIR::ECustomData::PrimitiveCustomData : MIR::ECustomData::InstanceCustomData}});
			};
			const auto Angle = Read(0), A = Read(1), K = Read(2);
			const auto DX = Wave.Unary(Op::Cosine, Angle), DY = Wave.Unary(Op::Sine, Angle);
			const auto KX = Mul(K, DX), KY = Mul(K, DY);
			const auto Omega = Wave.Unary(Op::Sqrt, Mul(Gravity, K));
			const auto Phase = Sub(Add(Add(Mul(KX, X), Mul(KY, Y)), Read(3)),
				Wave.Binary(Op::Fmod, Mul(Omega, Time), Tau));
			const auto Horizontal = Mul(Steepness, A);
			const auto NegativeHorizontal = Wave.Unary(Op::Negate, Horizontal);
			Terms[I] = {DX, DY, A, Horizontal, Mul(NegativeHorizontal, DX), Mul(NegativeHorizontal, DY), K,
				Wave.Vector3(KX, KY, Phase)};
		}

		// Invert horizontal Gerstner displacement while keeping the submitted XY fixed.
		// This lets neighboring water bodies share their authored coverage boundary.
		uint32 CorrectionX = Zero, CorrectionY = Zero;
		for (uint32 Iteration = 0; Iteration < WaterWaveInverseIterations; ++Iteration)
		{
			const auto Correction = Wave.Vector3(CorrectionX, CorrectionY, One);
			FTerms NextX, NextY;
			for (size_t I = 0; I < Terms.size(); ++I)
			{
				const auto& T = Terms[I];
				const auto Cos = Wave.Unary(Op::Cosine, Wave.Binary(Op::Dot, T.PhaseCoefficients, Correction));
				NextX[I] = Mul(T.CorrectionXFactor, Cos);
				NextY[I] = Mul(T.CorrectionYFactor, Cos);
			}
			CorrectionX = Sum(NextX);
			CorrectionY = Sum(NextY);
		}

		FTerms DZ, TXX, TXY, TXZ, TYY, TYZ;
		const auto Correction = Wave.Vector3(CorrectionX, CorrectionY, One);
		for (size_t I = 0; I < Terms.size(); ++I)
		{
			const auto& T = Terms[I];
			const auto Phase = Wave.Binary(Op::Dot, T.PhaseCoefficients, Correction);
			const auto Sin = Wave.Unary(Op::Sine, Phase), Cos = Wave.Unary(Op::Cosine, Phase);
			const auto Derivative = Mul(Mul(T.HorizontalAmplitude, T.K), Sin);
			const auto Vertical = Mul(Mul(T.Amplitude, T.K), Cos);
			DZ[I] = Mul(T.Amplitude, Sin);
			TXX[I] = Mul(Derivative, Mul(T.X, T.X));
			TXY[I] = Mul(Derivative, Mul(T.X, T.Y));
			TYY[I] = Mul(Derivative, Mul(T.Y, T.Y));
			TXZ[I] = Mul(Vertical, T.X);
			TYZ[I] = Mul(Vertical, T.Y);
		}
		const auto XY = Sub(Zero, Sum(TXY));
		const auto WaveNormal = Wave.Binary(Op::Cross, Wave.Vector3(Sub(One, Sum(TXX)), XY, Sum(TXZ)),
			Wave.Vector3(XY, Sub(One, Sum(TYY)), Sum(TYZ)), Type::Float3);
		const auto MouthData = Wave.Add({.Instruction = MIR::EExternal::VertexColor, .ResultType = Type::Float4});
		const auto MouthMask = Sub(One, Channel(MouthData, 3));
		const auto SeaWeight = Wave.Unary(Op::Saturate, Channel(MouthData, 0));
		const auto RiverFade = Sub(One, Mul(MouthMask, SeaWeight));
		const auto WaveWeight = Add(Sub(One, MouthMask), Mul(MouthMask, SeaWeight));
		const auto WaveHeight = Sum(DZ);
		// Add the slope of weight * wave height to the preblended base plane.
		const auto SlopeScale = Wave.Binary(Op::Divide, SeaWeight, Channel(WaveNormal, 2));
		const auto NegativeSlope = [&](uint8 Axis) {
			const auto Gradient = Mul(Sub(Channel(MouthData, Axis + 1), Wave.Constant(WaterMouthGradientZero)),
				Wave.Constant(1.f / WaterMouthGradientScale));
			return Sub(Mul(Channel(WaveNormal, Axis), SlopeScale), Mul(WaveHeight, Gradient));
		};
		using Space = EMaterialCoordinateSpace;
		const auto Transform = [&](uint32 Value, Space From, Space To) {
			return Wave.Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformDirection, {From, To}},
				.ResultType = Type::Float3, .Inputs = {Value}});
		};
		const auto Up = Wave.Vector3(Zero, Zero, One);
		const auto WorldZ = Channel(Transform(Up, Space::Tangent, Space::World), 2);
		const auto AddedSlope = Transform(Wave.Vector3(NegativeSlope(0), NegativeSlope(1), Zero), Space::World, Space::Tangent);
		const auto MouthNormal = Wave.Binary(Op::Add, Up, Scale3(AddedSlope, WorldZ), Type::Float3);
		const auto SurfaceNormal = Wave.Add({.Instruction = MIR::FOperator{Op::Lerp}, .ResultType = Type::Float3,
			.Inputs = {WaveNormal, MouthNormal, MouthMask}});
		// One crest per second moves along the cumulative travel time. Local spacing follows the flow speed.
		const auto TravelTime = Channel(SteepnessAndTravelTime, 1);
		const auto DistanceAndSpeed = UV(2), FlowDirection = UV(3);
		const auto Along = Channel(DistanceAndSpeed, 0), Speed = Channel(DistanceAndSpeed, 1);
		const auto Moving = Wave.Unary(Op::Saturate, Mul(Speed, Wave.Constant(4.f)));
		const auto Envelope = Add(Wave.Constant(.8f), Mul(Wave.Constant(.2f), Wave.Unary(Op::Sine, Mul(Along, Wave.Constant(.7f)))));
		const auto FlowPhase = Mul(Tau, Sub(Wave.Binary(Op::Fmod, TravelTime, One), Wave.Binary(Op::Fmod, Time, One)));
		const auto Slope = Mul(Mul(Wave.Constant(-.075f), RiverFade), Mul(Mul(Moving, Envelope), Wave.Unary(Op::Cosine, FlowPhase)));
		const auto FlowNormal = Wave.Vector3(Mul(Slope, Channel(FlowDirection, 0)), Mul(Slope, Channel(FlowDirection, 1)), Zero);

		auto DetailNormal = FlowNormal;
		const auto Texture = DetailTexture.IsConnected() ? Emitter.Resolve(DetailTexture) : MIR::FValue{};
		if (const auto* Resource = Texture.GetIndex(); Resource && *Resource != MIR::InvalidIndex)
		{
			const auto WorldPosition = Wave.Add({.Instruction = MIR::EExternal::WorldPosition, .ResultType = Type::Float3});
			const auto OriginHigh = Wave.Add({.Instruction = MIR::EExternal::ViewOriginHigh, .ResultType = Type::Float3});
			const auto OriginLow = Wave.Add({.Instruction = MIR::EExternal::ViewOriginLow, .ResultType = Type::Float3});
			const auto CameraPosition = Wave.Add({.Instruction = MIR::EExternal::CameraPosition, .ResultType = Type::Float3});
			const auto ViewDistance = Wave.Unary(Op::Length, Wave.Binary(Op::Subtract, WorldPosition, CameraPosition, Type::Float3));
			const auto DistanceFade = Sub(One, Wave.Add({.Instruction = MIR::FOperator{Op::SmoothStep}, .ResultType = Type::Float,
				.Inputs = {Wave.Constant(16.f), Wave.Constant(60.f), ViewDistance}}));
			const auto IsRiver = Wave.Binary(Op::Step, Wave.Constant(.01f), Wave.Binary(Op::Dot, FlowDirection, FlowDirection));
			const auto DetailWeight = Mul(DistanceFade, Wave.Add({.Instruction = MIR::FOperator{Op::Lerp}, .ResultType = Type::Float,
				.Inputs = {Sub(One, IsRiver), SeaWeight, MouthMask}}));

			const auto Sample = [&](float RepeatMeters, float USpeed, float VSpeed, bool bRotate) {
				const auto Period = Wave.Constant(RepeatMeters);
				const auto UVLane = [&](uint8 Axis, float Sign, float Speed) {
					// Wrap the uniform origin in meters before adding the camera-relative position.
					// Keeping the varying coordinate unwrapped preserves implicit mip gradients.
					const auto WrappedHigh = Wave.Binary(Op::Fmod, Channel(OriginHigh, Axis), Period);
					const auto Position = Add(Add(WrappedHigh, Channel(OriginLow, Axis)), Channel(WorldPosition, Axis));
					return Add(Mul(Position, Wave.Constant(Sign / RepeatMeters)),
						Wave.Unary(Op::Frac, Mul(Time, Wave.Constant(Speed))));
				};
				const auto Coordinates = bRotate ? Wave.Vector2(UVLane(1, -1.f, USpeed), UVLane(0, 1.f, VSpeed))
					: Wave.Vector2(UVLane(0, 1.f, USpeed), UVLane(1, 1.f, VSpeed));
				const auto RGBA = Wave.Add({.Instruction = MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D},
					.ResultType = Type::Float4, .Inputs = {*Resource, Coordinates}});
				const auto RG = Wave.Add({.Instruction = MIR::FSwizzle{2, {0, 1}}, .ResultType = Type::Float2, .Inputs = {RGBA}});
				return Wave.Unary(Op::DecodeNormalRG, RG, Type::Float3);
			};
			const auto A = Sample(8.f, .022f, .01f, false);
			const auto B = Sample(4.5f, -.017f, .029f, true);
			// Rotate the second layer's normal from its UV frame back into world XY.
			const auto StrengthA = Wave.Constant(.095f), StrengthB = Wave.Constant(.055f);
			const auto Slopes = Wave.Vector3(
				Add(Mul(StrengthA, Channel(A, 0)), Mul(StrengthB, Channel(B, 1))),
				Sub(Mul(StrengthA, Channel(A, 1)), Mul(StrengthB, Channel(B, 0))), Zero);
			DetailNormal = Wave.Binary(Op::Add, DetailNormal,
				Scale3(Transform(Slopes, Space::World, Space::Tangent), DetailWeight), Type::Float3);
		}
		const auto Normal = Wave.Unary(Op::Normalize, Wave.Binary(Op::Add, SurfaceNormal, DetailNormal, Type::Float3), Type::Float3);
		Emitter.Output(0, Wave.Vector3(Zero, Zero, Mul(WaveWeight, WaveHeight)));
		Emitter.Output(1, Normal);
	}
}
