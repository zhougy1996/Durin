#include "MaterialExpressionGerstnerWaves.h"

#include "Materials/MaterialExpressionBuild.h"
#include "WaterWaveTypes.h"

namespace Durin
{
	auto DMaterialExpressionGerstnerWaves::GetCreationName() const -> std::string_view { return "Evaluate Gerstner Waves"; }
	auto DMaterialExpressionGerstnerWaves::GetCreationDescription() const -> std::string_view { return "Evaluates water displacement and tangent-space normals."; }
	auto DMaterialExpressionGerstnerWaves::GetMenuCategory() const -> std::string_view { return "Water"; }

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
		const auto Steepness = Channel(UV(1), 0);
		const auto Time = Wave.Add({.Instruction = MIR::EExternal::Time});
		const auto Gravity = Wave.Constant(9.81f);
		const auto Tau = Wave.Constant(6.28318530718f);
		const auto Mul = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Multiply, A, B); };
		const auto Add = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Add, A, B); };
		const auto Sub = [&](uint32 A, uint32 B) { return Wave.Binary(Op::Subtract, A, B); };
		using FTerms = std::array<uint32, MaxWaterWaves>;
		const auto Sum = [&](FTerms Values) {
			for (size_t Count = Values.size(); Count > 1; Count /= 2)
				for (size_t I = 0; I < Count / 2; ++I) Values[I] = Add(Values[I * 2], Values[I * 2 + 1]);
			return Values.front();
		};
		struct FWaveTerms
		{
			uint32 X, Y, Amplitude, HorizontalAmplitude, NegHorizontalAmplitude, K, KX, KY, Phase;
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
			Terms[I] = {DX, DY, A, Horizontal, Wave.Unary(Op::Negate, Horizontal), K, KX, KY, Phase};
		}

		// Invert horizontal Gerstner displacement while keeping the submitted XY fixed.
		// This lets neighboring water bodies share their authored coverage boundary.
		uint32 CorrectionX = Zero, CorrectionY = Zero;
		const auto PhaseAtCorrection = [&](const FWaveTerms& T) {
			return Add(T.Phase, Add(Mul(T.KX, CorrectionX), Mul(T.KY, CorrectionY)));
		};
		for (uint32 Iteration = 0; Iteration < WaterWaveInverseIterations; ++Iteration)
		{
			FTerms NextX, NextY;
			for (size_t I = 0; I < Terms.size(); ++I)
			{
				const auto& T = Terms[I];
				const auto Horizontal = Mul(T.NegHorizontalAmplitude, Wave.Unary(Op::Cosine, PhaseAtCorrection(T)));
				NextX[I] = Mul(T.X, Horizontal);
				NextY[I] = Mul(T.Y, Horizontal);
			}
			CorrectionX = Sum(NextX);
			CorrectionY = Sum(NextY);
		}

		FTerms DZ, TXX, TXY, TXZ, TYY, TYZ;
		for (size_t I = 0; I < Terms.size(); ++I)
		{
			const auto& T = Terms[I];
			const auto Phase = PhaseAtCorrection(T);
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
		const auto Normal = Wave.Unary(Op::Normalize, Wave.Binary(Op::Cross, Wave.Vector3(Sub(One, Sum(TXX)), XY, Sum(TXZ)),
			Wave.Vector3(XY, Sub(One, Sum(TYY)), Sum(TYZ)), Type::Float3), Type::Float3);
		Emitter.Output(0, Wave.Vector3(Zero, Zero, Sum(DZ)));
		Emitter.Output(1, Normal);
	}
}
