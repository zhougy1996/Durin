#include "MaterialExpressionGerstnerWaves.h"

#include "Materials/MaterialExpressionBuild.h"
#include "WaterMaterialInputs.h"
#include "WaterWaveTypes.h"

namespace Durin
{
	auto DMaterialExpressionGerstnerWaves::GetCreationName() const -> std::string_view { return "Evaluate Gerstner Waves"; }
	auto DMaterialExpressionGerstnerWaves::GetCreationDescription() const -> std::string_view { return "Evaluates water displacement and tangent-space normals."; }
	auto DMaterialExpressionGerstnerWaves::GetMenuCategory() const -> std::string_view { return "Water"; }

	using Op = MIR::EOperator;
	using Type = EMaterialProgramValueType;

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionGerstnerWaves::GetOutputs() const -> std::span<const FMaterialExpressionOutput>
	{
		static constexpr FMaterialExpressionOutput Outputs[]{
			{"World Displacement", Type::Float3}, {"Tangent Normal", Type::Float3}};
		return Outputs;
	}
#endif

	auto DMaterialExpressionGerstnerWaves::Build(MIR::FEmitter& E) const -> void
	{
		static_assert(MaxWaterWaves == 16 && WaterWaveInverseIterations == 4);
		static const MIR::FShaderFunctionCall Solve([] {
			MIR::FShaderFunction Function{
				.Result = {Type::Float4, EMaterialEvaluationStage::Both},
				.Parameters = {Type::Float2, Type::Float, Type::Float},
				.Body =
#include "GerstnerWaves.slang.inl"
			};
			Function.Parameters.insert(Function.Parameters.end(), MaxWaterWaves, Type::Float4);
			return Function;
		}());

		std::array<uint32, 3 + MaxWaterWaves> Args{
			WaterMaterialInputs::ReadZoneXY(E), WaterMaterialInputs::ReadSteepness(E),
			E.Emit({.Instruction = MIR::EExternal::Time})};
		for (uint32 I = 0; I < MaxWaterWaves; ++I)
			Args[3 + I] = WaterMaterialInputs::ReadPackedWave(E, I);

		const auto Waves = E.CallShaderFunction(Solve, Args);
		const auto WaveNormal = E.ValidCast(Waves, Type::Float3);
		const auto WaveHeight = E.Channel(Waves, 3);
		const auto Zero = E.Constant(0), One = E.Constant(1);
		const WaterMaterialInputs::FMouth Mouth(E);
		const auto MouthMask = E.Subtract(One, Mouth.OutsideMask());
		const auto SeaWeight = E.UnaryArithmetic(Op::Saturate, Mouth.OceanWeight());
		const auto WaveWeight = E.Add(E.Subtract(One, MouthMask), E.Multiply(MouthMask, SeaWeight));
		// Add the slope of weight * wave height to the preblended base plane.
		const auto SlopeScale = E.Divide(SeaWeight, E.Channel(WaveNormal, 2));
		const auto NegativeSlope = [&](uint8 Axis) {
			const auto Gradient = Mouth.Gradient(Axis);
			return E.Subtract(E.Multiply(E.Channel(WaveNormal, Axis), SlopeScale), E.Multiply(WaveHeight, Gradient));
		};
		using Space = EMaterialCoordinateSpace;
		const auto Up = E.Vector3(Zero, Zero, One);
		const auto WorldZ = E.Channel(E.TransformDirection(Up, Space::Tangent, Space::World), 2);
		const auto AddedSlope = E.TransformDirection(E.Vector3(NegativeSlope(0), NegativeSlope(1), Zero), Space::World, Space::Tangent);
		const auto MouthNormal = E.Add(Up, E.Multiply(AddedSlope, E.ValidCast(WorldZ, Type::Float3)));
		const auto SurfaceNormal = E.LerpWithScalarWeight(WaveNormal, MouthNormal, MouthMask);
		const auto Normal = E.UnaryArithmetic(Op::Normalize, SurfaceNormal);
		E.Output(0, E.Vector3(Zero, Zero, E.Multiply(WaveWeight, WaveHeight)));
		E.Output(1, Normal);
	}
}
