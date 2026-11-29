#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "WaterMaterialRecipe.h"
#include "WaterSurfaceTypes.h"

namespace Durin::WaterMaterialRecipe
{
	namespace
	{

		using Type = EMaterialProgramValueType;
		class FWaterMaterialBuilder
		{
		public:
			MIR::FCompilerInput Input;
			auto Add(MIR::FNode Node) -> uint32
			{
				if (!MIR::Matches(Node.GetInstruction(), MIR::FConstant{}))
				{
					std::vector<FMaterialValueSemantics> Arguments;
					for (uint32 Slot = 0; Slot < Node.Inputs.size(); ++Slot)
					{
						auto V = Input.IR.Nodes[Node.Inputs[Slot]].GetSemantics();
						if (Node.ScalarBroadcastMask & (1u << Slot)) V.Type = Type::Float;
						Arguments.push_back(V);
					}
					const auto S = ResolveMaterialProgramNodeSemantics(Node.GetInstruction(), Node.ResultType, Arguments);
					check(S.has_value());
					Node.LegalStages = S->Stages; Node.SpatialKind = S->Kind; Node.CoordinateSpace = S->Space;
				}
				Input.IR.Nodes.push_back(std::move(Node));
				return uint32(Input.IR.Nodes.size() - 1);
			}
			auto C(float V) -> uint32 { return Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{V}}}); }
			auto U(MIR::FInstruction Code, uint32 A, Type T = Type::Float) -> uint32 { return Add({.Instruction = Code, .ResultType = T, .Inputs = {A}}); }
			auto B(MIR::FInstruction Code, uint32 A, uint32 B, Type T = Type::Float) -> uint32 { return Add({.Instruction = Code, .ResultType = T, .Inputs = {A, B}}); }
			auto V3(uint32 X, uint32 Y, uint32 Z) -> uint32 { return Add({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = Type::Float3, .Inputs = {X, Y, Z}}); }
			auto Scale(uint32 Vector, uint32 Scalar) -> uint32
			{
				return Add({.Instruction = MIR::FOperator{MIR::EOperator::Multiply}, .ResultType = Type::Float3, .ScalarBroadcastMask = 2,
					.Inputs = {Vector, U(MIR::FInstruction{MIR::EComposite::Splat3}, Scalar, Type::Float3)}});
			}
		};

	}

	auto BuildInput() -> MIR::FCompilerInput
	{
		FWaterMaterialBuilder B;
		B.Input.StaticProperties.bTwoSided = true;
		B.Input.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
		B.Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::PixelNormalOffset;
		B.Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal = {.02f, .18f, .24f};
		B.Input.IR.GetAttribute(EMaterialProperty::MP_Roughness).Literal = {.22f};
		B.Input.IR.GetAttribute(EMaterialProperty::MP_Opacity).Literal = {0.f};
		const auto WorldPosition = B.Add({.Instruction = MIR::EExternal::WorldPosition, .ResultType = Type::Float3});
		const auto ViewPosition = B.Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformPosition, FMaterialTransformPayload{EMaterialCoordinateSpace::World, EMaterialCoordinateSpace::View}}, .ResultType = Type::Float3, .Inputs = {WorldPosition}});
		const auto ViewDepth = B.Add({.Instruction = MIR::FSwizzle{1, {0}}, .Inputs = {ViewPosition}});
		const auto DepthFraction = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Saturate}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Divide}}, ViewDepth, B.C(50.f)));
		auto& Refraction = B.Input.IR.GetAttribute(EMaterialProperty::MP_Refraction);
		Refraction.bExpression = true;
		Refraction.ExpressionIndex = B.Add({.Instruction = MIR::FOperator{MIR::EOperator::Lerp}, .Inputs = {B.C(1.15f), B.C(1.02f), DepthFraction}});
		const auto Zero = B.C(0), One = B.C(1);
		const auto UV = B.Add({.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2, .Inputs = {Zero}});
		auto Channel = [&](uint8 I) { return B.Add({.Instruction = MIR::FSwizzle{1, {I}}, .Inputs = {UV}}); };
		const auto X = Channel(0), Y = Channel(1), Time = B.Add({.Instruction = MIR::EExternal::Time});
		const auto ReadParameter = [&](uint32 Index) {
			return B.Add({.Instruction = MIR::FCustomDataRead{Index, MIR::ECustomData::PrimitiveCustomData}});
		};
		std::array<uint32, WaterWaveDataStart> Parameters;
		for (uint32 I = 0; I < Parameters.size(); ++I) Parameters[I] = ReadParameter(I);
		const auto BaseK = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Divide}}, B.C(6.28318530718f), Parameters[1]);
		const auto Gravity = B.C(9.81f);
		uint32 DX = Zero, DY = Zero, DZ = Zero, TXX = One, TXY = Zero, TXZ = Zero, TYY = One, TYZ = Zero;
		for (uint32 I = 0; I < MaxWaterWaves; ++I)
		{
			uint32 DirectionX, DirectionY, Weight, Frequency;
			if (I < PrimitiveWaterWaves)
			{
				const uint32 Slot = WaterWaveDataStart + I * WaterWaveDataStride;
				DirectionX = ReadParameter(Slot);
				DirectionY = ReadParameter(Slot + 1);
				Weight = ReadParameter(Slot + 2);
				Frequency = ReadParameter(Slot + 3);
			}
			else
			{
				const uint32 Slot = (I - PrimitiveWaterWaves) * InstanceWaterWaveStride;
				auto Instance = [&](uint32 Index) {
					return B.Add({.Instruction = MIR::FCustomDataRead{Index, MIR::ECustomData::InstanceCustomData}});
				};
				const auto Angle = Instance(Slot);
				DirectionX = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}}, Angle);
				DirectionY = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}}, Angle);
				Weight = Instance(Slot + 1);
				Frequency = Instance(Slot + 2);
			}
			const auto A = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Parameters[0], Weight);
			const auto K = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, BaseK, Frequency);
			const auto QA = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Parameters[3], A);
			const auto Dot = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, X, DirectionX), B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Y, DirectionY));
			const auto Omega = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Parameters[2], B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sqrt}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Gravity, K)));
			const auto Phase = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, K, Dot), B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Omega, Time));
			const auto Sin = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Sine}}, Phase), Cos = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cosine}}, Phase);
			const auto Horizontal = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, QA, Cos), Derivative = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, QA, K), Sin);
			DX = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, DX, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Horizontal, DirectionX));
			DY = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, DY, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Horizontal, DirectionY));
			DZ = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, DZ, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, A, Sin));
			TXX = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, TXX, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Derivative, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, DirectionX, DirectionX)));
			TXY = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, TXY, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Derivative, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, DirectionX, DirectionY)));
			TYY = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, TYY, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Derivative, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, DirectionY, DirectionY)));
			const auto Vertical = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, A, K), Cos);
			TXZ = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, TXZ, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Vertical, DirectionX));
			TYZ = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, TYZ, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Vertical, DirectionY));
		}
		uint32 Offset = 0;
		const std::array Components{DX, DY, DZ};
		for (uint32 I = 0; I < 3; ++I)
		{
			FMaterialProgramLiteral Axis{};
			if (I == 0) Axis.X = 1; else if (I == 1) Axis.Y = 1; else Axis.Z = 1;
			const auto LocalAxis = B.Add({.Instruction = MIR::FConstant{Axis}, .ResultType = Type::Float3,
				.SpatialKind = EMaterialSpatialKind::Direction, .CoordinateSpace = EMaterialCoordinateSpace::Object});
			const auto WorldAxis = B.Add({.Instruction = MIR::FTransform{MIR::ETransform::TransformDirection, FMaterialTransformPayload{EMaterialCoordinateSpace::Object, EMaterialCoordinateSpace::World}}, .ResultType = Type::Float3, .Inputs = {LocalAxis}});
			const auto Term = B.Scale(WorldAxis, Components[I]);
			Offset = I ? B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, Offset, Term, Type::Float3) : Term;
		}
		B.Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = true; B.Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;
		const auto Normal = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Normalize}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Cross}}, B.V3(TXX, TXY, TXZ), B.V3(TXY, TYY, TYZ), Type::Float3), Type::Float3);
		const auto XY = B.Add({.Instruction = MIR::FSwizzle{2, {0, 1}}, .ResultType = Type::Float2, .Inputs = {Normal}});
		const auto Half = B.Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f, .5f}}, .ResultType = Type::Float2});
		const auto Encoded = B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Add}}, B.B(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, XY, Half, Type::Float2), Half, Type::Float2);
		auto& Root = B.Input.IR.GetAttribute(EMaterialProperty::MP_Normal);
		Root.bExpression = true; Root.ExpressionIndex = B.U(MIR::FInstruction{MIR::FOperator{MIR::EOperator::DecodeNormalRG}}, Encoded, Type::Float3);
		auto SetWaterOutput = [&](FGuid Slot, Type ResultType, FMaterialProgramLiteral Value) {
			auto& Output = B.Input.IR.GetCustomOutput(Slot);
			Output.bExpression = true;
			Output.ExpressionIndex = B.Add({.Instruction = MIR::FConstant{Value}, .ResultType = ResultType});
		};
		SetWaterOutput(SingleLayerWater::Scattering, Type::Float3, {.00035f, .00065f, .0009f});
		SetWaterOutput(SingleLayerWater::Absorption, Type::Float3, {.004f, .0012f, .00065f});
		SetWaterOutput(SingleLayerWater::PhaseG, Type::Float, {.2f});
		SetWaterOutput(SingleLayerWater::ColorScale, Type::Float3, {1.f, 1.f, 1.f});
		return std::move(B.Input);
	}

}
