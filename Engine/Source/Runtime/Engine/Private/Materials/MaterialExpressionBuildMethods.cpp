#include "Materials/MaterialExpressionBuild.h"
#include "Math/Constants.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"

namespace Durin
{

	auto DMaterialExpressionVertexInterpolator::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Numeric(MIR::FVertexInterpolator{}, ResultType, {Input}));
	}

	auto DMaterialExpressionScalarConstant::Build(MIR::FEmitter& Emitter) const -> void
	{
		const std::array Components{Value};
		return Emitter.Output(0, Emitter.Literal(Components));
	}

	auto DMaterialExpressionScalarParameter::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Parameter(Metadata.Name, EMaterialParameterType::Scalar));
	}

	auto DMaterialExpressionVector2Constant::Build(MIR::FEmitter& Emitter) const -> void
	{
		const std::array Components{static_cast<float>(Value[0]), static_cast<float>(Value[1])};
		return Emitter.Output(0, Emitter.Literal(Components));
	}

	auto DMaterialExpressionVector3Constant::Build(MIR::FEmitter& Emitter) const -> void
	{
		const std::array Components{static_cast<float>(Value[0]), static_cast<float>(Value[1]), static_cast<float>(Value[2])};
		return Emitter.Output(0, Emitter.Literal(Components,
			bTangentSpaceNormal ? EMaterialSpatialKind::Normal : EMaterialSpatialKind::None,
			bTangentSpaceNormal ? EMaterialCoordinateSpace::Tangent : EMaterialCoordinateSpace::None));
	}

	auto DMaterialExpressionVector4Constant::Build(MIR::FEmitter& Emitter) const -> void
	{
		const std::array Components{static_cast<float>(Value[0]), static_cast<float>(Value[1]), static_cast<float>(Value[2]), static_cast<float>(Value[3])};
		return Emitter.Output(0, Emitter.Literal(Components));
	}

	auto DMaterialExpressionVector4Parameter::Build(MIR::FEmitter& Emitter) const -> void
	{
		using Type = EMaterialProgramValueType;
		const auto Value = Emitter.Parameter(Metadata.Name, EMaterialParameterType::Vector4);
		Emitter.Output(5, Value);
		if (Value == MIR::InvalidIndex) return;
		for (uint8 Channel = 0; Channel < 4; ++Channel)
			Emitter.Output(Channel + 1, Emitter.Emit({.Instruction = MIR::FSwizzle{1, {Channel}},
				.ResultType = Type::Float, .Inputs = {Value}}));
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FSwizzle{3, {0, 1, 2}},
			.ResultType = Type::Float3, .Inputs = {Value}}));
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionVector4Parameter::GetOutputs() const -> std::span<const FMaterialExpressionOutput>
	{
		using Type = EMaterialProgramValueType;
		static constexpr FMaterialExpressionOutput Outputs[]{
			{"RGB", Type::Float3}, {"R", Type::Float}, {"G", Type::Float},
			{"B", Type::Float}, {"A", Type::Float}, {"RGBA", Type::Float4}};
		return Outputs;
	}
#endif

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionTextureParameter::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		if (Index != 0) return {};
		return FMaterialExpressionOutput{.Name = {}, .Type = DefaultValue.Dimension == EMaterialTextureDimension::TextureCube
			? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D};
	}

	auto DMaterialExpressionCollectionParameter::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		if (Index != 0 || !IsValid(Collection.Get())) return {};
		const auto* Declaration = Collection->FindDeclaration(ParameterId);
		if (!Declaration) return {};
		using Type = EMaterialProgramValueType;
		Type Result;
		switch (Declaration->Type)
		{
		case EMaterialParameterType::Scalar: Result = Type::Float; break;
		case EMaterialParameterType::Vector2: Result = Type::Float2; break;
		case EMaterialParameterType::Vector: Result = Type::Float3; break;
		case EMaterialParameterType::Vector4: Result = Type::Float4; break;
		default: return {};
		}
		return FMaterialExpressionOutput{.Name = {}, .Type = Result};
	}
#endif

	auto DMaterialExpressionTextureParameter::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (!DefaultValue.IsValid()) return Emitter.Fail("Texture parameter resource, dimension or sampling policy is invalid.");
		return Emitter.Output(0, Emitter.Parameter(Metadata.Name, EMaterialParameterType::Texture, DefaultValue.Dimension));
	}

	auto DMaterialExpressionCollectionParameter::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (!Collection)
			return Emitter.Fail("Collection parameter expression has no collection asset.");
		Emitter.Output(0, Emitter.CollectionParameter(*Collection, ParameterId));
	}

	auto DMaterialExpressionNumeric::GetNumericResultType(const MIR::FInstruction& Opcode) const
		-> std::optional<EMaterialProgramValueType>
	{
		if (const auto* AuthoredType = GetAuthoredResultType()) return *AuthoredType;
		using Type = EMaterialProgramValueType;
		for (const auto Candidate : {Type::Float, Type::Float2, Type::Float3, Type::Float4})
			if (GetMaterialProgramNodeSignature(Opcode, Candidate)) return Candidate;
		return {};
	}

	auto DMaterialExpressionNumeric::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return GetNumericInputInfo(Index, {});
	}

	auto DMaterialExpressionNumeric::GetNumericInputInfo(int32 Index, std::initializer_list<std::string_view> Names) const
		-> FMaterialExpressionInputInfo
	{
		const auto Info = GetCreationInfo();
		if (!Info.Instruction || Index < 0 || static_cast<uint32>(Index) >= GetAuthoredInputCount()) return {};
		const auto Name = static_cast<size_t>(Index) < Names.size() ? Names.begin()[Index] : std::string_view{};
		FMaterialExpressionInputInfo Input{.Name = Name.empty() ? "Value" : Name};
		if (const auto Type = GetNumericResultType(*Info.Instruction))
			if (const auto Signature = GetMaterialProgramNodeSignature(*Info.Instruction, *Type);
				Signature && Index < Signature->InputCount && Signature->Inputs[Index].size() == 1)
				Input.Type = Signature->Inputs[Index].front();
		return Input;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionNumeric::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		if (Index != 0) return {};
		if (const auto Opcode = GetCreationInfo().Instruction)
			if (const auto Type = GetNumericResultType(*Opcode))
				return FMaterialExpressionOutput{.Name = {}, .Type = *Type};
		return {};
	}
#endif

	auto DMaterialExpressionAdd::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Add}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionSubtract::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Subtract}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionMultiply::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Multiply}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionDivide::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Divide}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionMinimum::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Minimum}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionMaximum::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Maximum}, ResultType, {*GetNumericInputDefault(0), *GetNumericInputDefault(1)}));
	}

	auto DMaterialExpressionNegate::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Negate}, ResultType, {Input}));
	}

	auto DMaterialExpressionOneMinus::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::OneMinus}, .ResultType = ResultType,
			.Inputs = {Emitter.InputDefaultFloat(Input, 0.f)}}));
	}

	namespace
	{
		auto BuildTrigonometric(MIR::FEmitter& Emitter, MIR::EOperator Operation, EMaterialProgramValueType Type,
			const FMaterialExpressionInput& Input, float Period) -> void
		{
			auto Angle = Emitter.ResolveIndex(Input);
			if (Period > 0.f)
			{
				const float Scale = TwoPi / Period;
				Angle = Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Multiply}, .ResultType = Type,
					.Inputs = {Angle, Emitter.Literal(std::span(&Scale, 1))}});
			}
			Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{Operation}, .ResultType = Type, .Inputs = {Angle}}));
		}
	}

	auto DMaterialExpressionSaturate::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Saturate}, .ResultType = ResultType,
			.Inputs = {Emitter.ResolveIndex(Input)}}));
	}

	auto DMaterialExpressionNormalize::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Normalize}, .ResultType = ResultType,
			.Inputs = {Emitter.ResolveIndex(VectorInput)}}));
	}

	auto DMaterialExpressionSine::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTrigonometric(Emitter, MIR::EOperator::Sine, ResultType, Input, Period);
	}

	auto DMaterialExpressionCosine::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTrigonometric(Emitter, MIR::EOperator::Cosine, ResultType, Input, Period);
	}

	namespace
	{
		// UE's numeric constructor pads wider vectors with zero and replicates scalars.
		auto CastGeometryOperand(MIR::FEmitter& Emitter, uint32 Value, EMaterialProgramValueType Width) -> uint32
		{
			using Type = EMaterialProgramValueType;

			const auto& Source = Emitter.GetNode(Value);
			const auto SourceType = Source.ResultType;
			if (SourceType >= Width || SourceType == Type::Float || Width > Type::Float4)
				return Emitter.ValidCast(Value, Width);
			if (Source.SpatialKind != EMaterialSpatialKind::None)
			{
				Emitter.Fail("Use an explicit component mask to resize a spatial value.");
				return MIR::InvalidIndex;
			}
			const float Zero = 0.f;
			std::vector<uint32> Components(static_cast<size_t>(Width) + 1, Emitter.Literal(std::span(&Zero, 1)));
			for (uint8 Lane = 0; Lane <= static_cast<uint8>(SourceType); ++Lane)
				Components[Lane] = Emitter.Emit({.Instruction = MIR::FSwizzle{1, {Lane, 0, 0, 0}}, .ResultType = Type::Float, .Inputs = {Value}});
			const auto Make = Width == Type::Float3 ? MIR::FInstruction{MIR::EComposite::MakeFloat3} : MIR::FInstruction{MIR::EComposite::MakeFloat4};
			return Emitter.Emit({.Instruction = Make, .ResultType = Width, .Inputs = std::move(Components)});
		}

		auto BuildVectorProduct(MIR::FEmitter& Emitter, MIR::EOperator Operation,
			const FMaterialExpressionInput& A, const FMaterialExpressionInput& B) -> void
		{
			using Type = EMaterialProgramValueType;
			const auto Left = Emitter.ResolveIndex(A);
			const auto Right = Emitter.ResolveIndex(B);
			if (Left == MIR::InvalidIndex || Right == MIR::InvalidIndex) return;
			const bool Cross = Operation == MIR::EOperator::Cross;
			const auto Width = Emitter.GetNode(Left).ResultType;
			if (Width > Type::Float4 || (Cross && Width != Type::Float3))
				return Emitter.Fail("A vector product requires numeric inputs and Cross requires a Float3 first input.");
			Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{Operation}, .ResultType = Cross ? Type::Float3 : Type::Float,
				.Inputs = {Left, CastGeometryOperand(Emitter, Right, Width)}}));
		}
	}

	auto DMaterialExpressionDot::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildVectorProduct(Emitter, MIR::EOperator::Dot, A, B);
	}

	auto DMaterialExpressionCross::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildVectorProduct(Emitter, MIR::EOperator::Cross, A, B);
	}

	auto DMaterialExpressionLength::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Length}, .ResultType = EMaterialProgramValueType::Float,
			.Inputs = {Emitter.ResolveIndex(Input)}}));
	}

	auto DMaterialExpressionDistance::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(A);
		const auto Right = Emitter.ResolveIndex(B);
		if (Left == MIR::InvalidIndex || Right == MIR::InvalidIndex) return;
		const auto Width = std::max(Emitter.GetNode(Left).ResultType, Emitter.GetNode(Right).ResultType);
		if (Width > EMaterialProgramValueType::Float4) return Emitter.Fail("Distance requires numeric inputs.");
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Distance}, .ResultType = EMaterialProgramValueType::Float,
			.Inputs = {CastGeometryOperand(Emitter, Left, Width), CastGeometryOperand(Emitter, Right, Width)}}));
	}

	auto DMaterialExpressionPow::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Pow}, .ResultType = ResultType,
			.Inputs = {Emitter.ResolveIndex(Base), Emitter.InputDefaultFloat(Exponent, ConstExponent)}}));
	}

#define DURIN_BUILD_MATERIAL_UNARY(ClassName, OpcodeName) \
	auto ClassName::Build(MIR::FEmitter& Emitter) const -> void \
	{ \
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::OpcodeName}, .ResultType = ResultType, .Inputs = {Emitter.ResolveIndex(Input)}})); \
	}
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionAbsolute, Absolute)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionSqrt, Sqrt)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionExp, Exp)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionLog, Log)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionFloor, Floor)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionCeil, Ceil)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionRound, Round)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionFrac, Frac)
	DURIN_BUILD_MATERIAL_UNARY(DMaterialExpressionSign, Sign)
#undef DURIN_BUILD_MATERIAL_UNARY

	auto DMaterialExpressionFmod::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Fmod}, .ResultType = ResultType,
			.Inputs = {Emitter.ResolveIndex(A), Emitter.ResolveIndex(B)}}));
	}

	auto DMaterialExpressionStep::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Step}, .ResultType = ResultType,
			.Inputs = {Emitter.InputDefaultFloat(Y, ConstY), Emitter.InputDefaultFloat(X, ConstX)}}));
	}

	auto DMaterialExpressionSmoothStep::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::SmoothStep}, ResultType,
			{*GetNumericInputDefault(0), *GetNumericInputDefault(1), *GetNumericInputDefault(2)}));
	}

	auto DMaterialExpressionReflect::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Reflect}, ResultType, {Incident, Normal}));
	}

	auto DMaterialExpressionClamp::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (!Input.IsConnected()) return Emitter.Fail("Clamp requires a connected Input.");
		constexpr float UnusedDefault = 0.f;
		const FMaterialNumericInputView Value{Input, false, std::span(&UnusedDefault, 1)};
		const auto Lower = *GetNumericInputDefault(1);
		const auto Upper = *GetNumericInputDefault(2);
		switch (ClampMode)
		{
		case EMaterialClampMode::Clamp: return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Clamp}, ResultType, {Value, Lower, Upper}));
		case EMaterialClampMode::ClampMin: return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Maximum}, ResultType, {Value, Lower}));
		case EMaterialClampMode::ClampMax: return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Minimum}, ResultType, {Value, Upper}));
		}
		Emitter.Fail("Clamp has an invalid mode.");
	}

	auto DMaterialExpressionLerp::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::Lerp}, ResultType,
			{*GetNumericInputDefault(0), *GetNumericInputDefault(1), *GetNumericInputDefault(2)}));
	}

	auto DMaterialExpressionMakeVector2::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::MakeFloat2, EMaterialProgramValueType::Float2, {X, Y}));
	}

	auto DMaterialExpressionMakeVector3::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::MakeFloat3, EMaterialProgramValueType::Float3, {X, Y, Z}));
	}

	auto DMaterialExpressionMakeVector4::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::MakeFloat4, EMaterialProgramValueType::Float4, {X, Y, Z, W}));
	}

	auto DMaterialExpressionSplat2::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::Splat2, EMaterialProgramValueType::Float2, {Input}));
	}

	auto DMaterialExpressionSplat3::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::Splat3, EMaterialProgramValueType::Float3, {Input}));
	}

	auto DMaterialExpressionSplat4::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EComposite::Splat4, EMaterialProgramValueType::Float4, {Input}));
	}

	auto DMaterialExpressionBlendNormalsRNM::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::FOperator{MIR::EOperator::BlendNormalsRNM}, EMaterialProgramValueType::Float3, {Base, Detail}));
	}

	static auto AttributeAssignment(MIR::FEmitter& Emitter, const FMaterialExpressionInput* Input) -> std::optional<uint32>
	{
		if (!Input) return {};
		if (Input->IsConnected()) return Emitter.ResolveIndex(*Input);
		if (Input->OutputIndex == 0) return {};
		Emitter.Fail("Disconnected attribute input has an output selector.");
		return MIR::InvalidIndex;
	}

	auto DMaterialExpressionMakeMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Aggregate(MIR::InvalidIndex, [&](EMaterialProperty Property) {
			return AttributeAssignment(Emitter, GetExpressionInputForProperty(Property));
		}));
	}

	auto DMaterialExpressionBlendMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(A), Right = Emitter.ResolveIndex(B);
		if (Left == MIR::InvalidIndex || Right == MIR::InvalidIndex) return;
		if (Alpha.Constant.size() != 1 || !std::isfinite(Alpha.Constant[0])
			|| (!Alpha.Connection.IsConnected() && Alpha.Connection.OutputIndex != 0))
			return Emitter.Fail("Attribute blend alpha has an invalid retained default or selector.");
		const auto Weight = Alpha.Connection.IsConnected()
			? Emitter.ValidCast(Emitter.ResolveIndex(Alpha.Connection), EMaterialProgramValueType::Float)
			: Emitter.Literal(Alpha.UseConstant ? std::span<const float>(Alpha.Constant) : std::span<const float>(std::array{.5f}));
		if (Weight == MIR::InvalidIndex) return;
		Emitter.Output(0, Emitter.Aggregate(MIR::InvalidIndex, [&](EMaterialProperty Property) -> std::optional<uint32> {
			const auto* Field = FMaterialAttributeDefinitionMap::Find(Property);
			const auto AValue = Emitter.Attribute(Left, Property);
			const auto BValue = Emitter.Attribute(Right, Property);
			if (AValue == MIR::InvalidIndex || BValue == MIR::InvalidIndex) return MIR::InvalidIndex;
			auto Value = Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Lerp}, .ResultType = Field->Semantics.Type,
				.Inputs = {AValue, BValue, Weight}});
			if (Field->Blend == EMaterialAttributeBlend::NormalizedNormal && Value != MIR::InvalidIndex)
				Value = Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Normalize}, .ResultType = Field->Semantics.Type, .Inputs = {Value}});
			return Value;
		}));
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionAppendVector::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		if (Index != 0) return {};
		using Type = EMaterialProgramValueType;
		const auto Width = [](auto&& Self, const DMaterialExpressionAppendVector& Append, uint32 Depth) -> uint32 {
			if (Depth >= MaterialProgramMaxDepth) return 5;
			uint32 Total = 0;
			for (const auto* Input : {&Append.A, &Append.B})
			{
				if (!Input->IsConnected()) continue;
				if (const auto* Nested = Cast<DMaterialExpressionAppendVector>(Input->Expression.Get()))
					Total += Input->OutputIndex == 0 ? Self(Self, *Nested, Depth + 1) : 5;
				else
				{
					std::optional<FMaterialExpressionOutput> Output;
					for (int32 Ordinal = 0; (Output = Input->Expression->GetOutput(Ordinal)); ++Ordinal)
						if (Output->StoredIndex.value_or(Ordinal) == Input->OutputIndex) break;
					if (!Output || Output->Type > Type::Float4) return 5;
					Total += static_cast<uint32>(Output->Type) + 1;
				}
				if (Total > 4) return 5;
			}
			return std::max(2u, Total);
		};
		const auto Components = Width(Width, *this, 0);
		return FMaterialExpressionOutput{.Name = {}, .Type = Components <= 4 ? static_cast<Type>(Components - 1) : Type::Float2};
	}
#endif

	auto DMaterialExpressionAppendVector::Build(MIR::FEmitter& Emitter) const -> void
	{
		std::vector<uint32> Scalars;
		for (const auto* Input : {&A, &B})
		{
			if (Input == &B && !B.IsConnected() && B.OutputIndex == 0) break;
			const auto Index = Emitter.ResolveIndex(*Input);
			if (Index == MIR::InvalidIndex) return;
			const auto Type = Emitter.GetNode(Index).ResultType;
			if (Type > EMaterialProgramValueType::Float4) return Emitter.Fail("Append Vector requires numeric inputs totaling at most four components.");
			const auto Width = static_cast<uint8>(Type) + 1;
			if (Scalars.size() + Width > 4) return Emitter.Fail("Append Vector exceeds four components.");
			for (uint8 Channel = 0; Channel < Width; ++Channel)
				Scalars.push_back(Width == 1 ? Index : Emitter.Emit({.Instruction = MIR::FSwizzle{1, {Channel, 0, 0, 0}},
					.ResultType = EMaterialProgramValueType::Float, .Inputs = {Index}}));
		}
		if (Scalars.size() < 2) return Emitter.Fail("Append Vector requires at least two components.");
		return Emitter.Output(0, Emitter.Emit({.Instruction = static_cast<MIR::EComposite>(static_cast<uint8>(MIR::EComposite::MakeFloat2) + Scalars.size() - 2),
			.ResultType = static_cast<EMaterialProgramValueType>(Scalars.size() - 1), .Inputs = std::move(Scalars)}));
	}

	auto DMaterialExpressionComponentMask::GetNumericResultType(const MIR::FInstruction&) const -> std::optional<EMaterialProgramValueType>
	{
		const auto Count = std::ranges::count(GetChannels(), true);
		return Count ? static_cast<EMaterialProgramValueType>(Count - 1) : EMaterialProgramValueType::Float;
	}

	auto DMaterialExpressionComponentMask::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Channels = GetChannels();
		MIR::FSwizzle Mask;
		for (uint8 Lane = 0; Lane < Channels.size(); ++Lane)
			if (Channels[Lane]) Mask.Components[Mask.Length++] = Lane;
		if (!Mask.Length) return Emitter.Fail("Component Mask requires at least one selected channel.");
		Emitter.Output(0, Emitter.Emit({.Instruction = Mask,
			.ResultType = static_cast<EMaterialProgramValueType>(Mask.Length - 1),
			.Inputs = {Emitter.ResolveIndex(Input)}}));
	}

	auto DMaterialExpressionWorldPosition::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EExternal::WorldPosition, .ResultType = EMaterialProgramValueType::Float3}));
	}

	auto DMaterialExpressionPrimitiveCustomData::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FCustomDataRead{DataIndex, MIR::ECustomData::PrimitiveCustomData},
			.ResultType = ResultType}));
	}

	auto DMaterialExpressionInstanceCustomData::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FCustomDataRead{DataIndex, MIR::ECustomData::InstanceCustomData},
			.ResultType = ResultType}));
	}

	auto DMaterialExpressionTime::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EExternal::Time, .ResultType = EMaterialProgramValueType::Float}));
	}

#define DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(ClassName, OpcodeValue, TypeValue) \
	auto ClassName::Build(MIR::FEmitter& Emitter) const -> void \
	{ \
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EExternal::OpcodeValue, \
			.ResultType = EMaterialProgramValueType::TypeValue})); \
	}

	namespace
	{
		auto SceneCoordinates(MIR::FEmitter& Emitter, const FMaterialNumericInput& Coordinates) -> uint32
		{
			if (!Coordinates.Connection.IsConnected() && Coordinates.Connection.OutputIndex != 0)
			{ Emitter.Fail("Disconnected scene coordinates have an output selector."); return MIR::InvalidIndex; }
			if (Coordinates.Constant.size() != 2 || !std::ranges::all_of(Coordinates.Constant, [](float V) { return std::isfinite(V); }))
			{ Emitter.Fail("Scene texture coordinates must be finite Float2."); return MIR::InvalidIndex; }
			if (Coordinates.Connection.IsConnected()) return Emitter.ResolveIndex(Coordinates.Connection);
			return Coordinates.UseConstant ? Emitter.Literal(Coordinates.Constant)
				: Emitter.Emit({.Instruction = MIR::EExternal::ScreenPosition, .ResultType = EMaterialProgramValueType::Float2});
		}
	}
	auto DMaterialExpressionSceneTexture::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FSceneTextureRead{SceneTextureId,
				bFiltered ? EMaterialSceneTextureFilter::Linear : EMaterialSceneTextureFilter::Point, MIR::ESceneTexture::SceneTexture}, .ResultType = EMaterialProgramValueType::Float4,
			.Inputs = {SceneCoordinates(Emitter, Coordinates)}}));
	}
	auto DMaterialExpressionSceneDepth::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FSceneTextureRead{EMaterialSceneTextureId::SceneDepth, EMaterialSceneTextureFilter::Point, MIR::ESceneTexture::SceneDepth}, .ResultType = EMaterialProgramValueType::Float3,
			.Inputs = {SceneCoordinates(Emitter, Coordinates)}}));
	}
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionCameraPosition, CameraPosition, Float3)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionCameraVector, CameraVector, Float3)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionProceduralSkyRadiance, ProceduralSkyRadiance, Float3)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionObjectPosition, ObjectPosition, Float3)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionVertexNormal, VertexNormal, Float3)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionScreenPosition, ScreenPosition, Float2)
	DURIN_DEFINE_MATERIAL_CONTEXT_BUILD(DMaterialExpressionViewSize, ViewSize, Float2)

#undef DURIN_DEFINE_MATERIAL_CONTEXT_BUILD

	auto DMaterialExpressionStaticBool::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.StaticBool(DeclarationId, DefaultValue));
	}

	auto DMaterialExpressionStaticSwitch::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.StaticSwitch(Condition, ResultType, FalseValue, TrueValue));
	}

	auto DMaterialExpressionQualitySwitch::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.QualitySwitch(ResultType, DefaultValue, Low, High));
	}

	auto DMaterialExpressionFeatureLevelSwitch::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.FeatureLevelSwitch(ResultType, DefaultValue, ES3_1, SM5, SM6));
	}

	namespace
	{
		auto BuildTransform(MIR::FEmitter& Emitter, MIR::ETransform Operation,
			const FMaterialNumericInput& Input, EMaterialCoordinateSpace Source,
			EMaterialCoordinateSpace Destination) -> void
		{
			Emitter.Output(0, Emitter.Transform(Operation, Input, Source, Destination));
		}
	}

	auto DMaterialExpressionTransformPosition::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTransform(Emitter, MIR::ETransform::TransformPosition, Input, Source, Destination);
	}

	auto DMaterialExpressionTransformDirection::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTransform(Emitter, MIR::ETransform::TransformDirection, Input, Source, Destination);
	}

	auto DMaterialExpressionTransformNormal::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTransform(Emitter, MIR::ETransform::TransformNormal, Input, Source, Destination);
	}

	auto DMaterialExpressionTextureCoordinates::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Numeric(MIR::EExternal::UVChannel, EMaterialProgramValueType::Float2, {Channel}));
	}

	namespace
	{
		auto ResolveUV(MIR::FEmitter& Emitter, const FMaterialNumericInput& UV) -> uint32
		{
			const auto& Input = UV.Connection;
			if (!Input.IsConnected() && Input.OutputIndex != 0)
			{
				Emitter.Fail("Disconnected UV input has an output selector.");
				return MIR::InvalidIndex;
			}
			if (UV.Constant.size() != 2
				|| !std::ranges::all_of(UV.Constant, [](float V) { return std::isfinite(V); }))
			{
				Emitter.Fail("Retained numeric default has an invalid width or non-finite component.");
				return MIR::InvalidIndex;
			}
			auto Index = Input.IsConnected() ? Emitter.ResolveIndex(Input)
				: UV.UseConstant ? Emitter.Literal(UV.Constant) : Emitter.Coordinates();
			if (Index != MIR::InvalidIndex && Emitter.GetNode(Index).ResultType != EMaterialProgramValueType::Float2)
			{
				Emitter.Fail("Texture2D coordinates require Float2.");
				return MIR::InvalidIndex;
			}
			return Index;
		}
		auto ResolveCubeDirection(MIR::FEmitter& Emitter, const FMaterialNumericInput& Direction) -> uint32
		{
			if (Direction.Constant.size() != 3 || !std::ranges::all_of(Direction.Constant, [](float V) { return std::isfinite(V); }))
			{
				Emitter.Fail("TextureCube direction requires a finite Float3 default.");
				return MIR::InvalidIndex;
			}
			if (!Direction.Connection.IsConnected() && Direction.Connection.OutputIndex)
			{
				Emitter.Fail("Disconnected Cube direction has an output selector.");
				return MIR::InvalidIndex;
			}
			return Direction.Connection.IsConnected() ? Emitter.ResolveIndex(Direction.Connection)
				: Emitter.Literal(Direction.UseConstant ? Direction.Constant : std::vector<float>{1,0,0});
		}
		template<class SampleExpression>
		auto EmitTextureRead(MIR::FEmitter& Emitter, const SampleExpression& Expression,
			uint32 Resource, uint32 Coordinates, std::span<const float> Fallback = {}) -> uint32
		{
			const auto Mode = Expression.ReadMode;
			if (Mode > EMaterialTextureReadMode::Grad)
			{
				Emitter.Fail("Texture read mode is unsupported.");
				return MIR::InvalidIndex;
			}
			constexpr bool bCube = requires { Expression.Direction; };
			MIR::FNode Node{.Instruction = MIR::FTextureRead{Mode, bCube ? MIR::ETexture::TextureSampleCube : MIR::ETexture::TextureSample2D},
				.ResultType = EMaterialProgramValueType::Float4, .Inputs = {Resource, Coordinates}};
			const auto ResolveOperand = [&](const FMaterialNumericInput& Operand, uint32 Width) {
				if (!Operand.Connection.IsConnected()
					&& Operand.Connection.OutputIndex != 0)
				{
					Emitter.Fail("Disconnected texture read operand has an output selector.");
					return MIR::InvalidIndex;
				}
				if (Operand.Constant.size() != Width || !std::ranges::all_of(Operand.Constant, [](float V) { return std::isfinite(V); }))
				{
					Emitter.Fail("Texture read operand has an invalid width or non-finite default.");
					return MIR::InvalidIndex;
				}
				return Operand.Connection.IsConnected() ? Emitter.ResolveIndex(Operand.Connection)
					: Emitter.Literal(Operand.UseConstant ? Operand.Constant : std::vector<float>(Width, 0.f));
			};
			if (Mode == EMaterialTextureReadMode::Level || Mode == EMaterialTextureReadMode::Bias)
				Node.Inputs.push_back(ResolveOperand(Expression.MipValue, 1));
			else if (Mode == EMaterialTextureReadMode::Grad)
			{
				Node.Inputs.push_back(ResolveOperand(Expression.DDX, bCube ? 3 : 2));
				Node.Inputs.push_back(ResolveOperand(Expression.DDY, bCube ? 3 : 2));
			}
			if (!Fallback.empty())
			{
				// A function's unbound texture folds to its constant fallback only after
				// validating the same active operands as a real resource read.
				std::vector<FMaterialValueSemantics> Semantics{{bCube ? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D}};
				for (size_t Slot = 1; Slot < Node.Inputs.size(); ++Slot)
				{
					if (Node.Inputs[Slot] == MIR::InvalidIndex) return MIR::InvalidIndex;
					Semantics.push_back(Emitter.GetNode(Node.Inputs[Slot]).GetSemantics());
				}
				if (!ResolveMaterialProgramNodeSemantics(Node.GetInstruction(), Node.ResultType, Semantics))
				{
					Emitter.Fail("Texture read operands have incompatible types or evaluation stages.");
					return MIR::InvalidIndex;
				}
				if constexpr (bCube)
				{
					const auto& Direction = Emitter.GetNode(Coordinates);
					const auto V = Direction.GetLiteral();
					if (MIR::Matches(Direction.GetInstruction(), MIR::FConstant{}) && V.X == 0 && V.Y == 0 && V.Z == 0)
					{
						Emitter.Fail("TextureCube direction must be nonzero.");
						return MIR::InvalidIndex;
					}
				}
				return Emitter.Literal(Fallback);
			}
			return Emitter.Emit(std::move(Node));
		}
		// Node-specific lowering: publish all sampled channels from one sample instruction.
		auto EmitSampleOutputs(MIR::FEmitter& Emitter, uint32 Sample, bool bDecodeNormal) -> void
		{
			if (Sample == MIR::InvalidIndex) return;
			Emitter.Output(static_cast<uint8>(EMaterialSampleOutput::RGBA), Sample);
			for (const auto& Output : GetMaterialSampleOutputs(MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}}))
			{
				if (Output.Id == EMaterialSampleOutput::RGBA) continue;
				const bool bDecode = bDecodeNormal && Output.Id == EMaterialSampleOutput::RGB;
				const uint8 Width = bDecode ? 2 : static_cast<uint8>(Output.Type) + 1;
				const auto Selected = Emitter.Emit({.Instruction = MIR::FSwizzle{Width, {Output.FirstComponent,
						static_cast<uint8>(Width > 1 ? 1 : 0), static_cast<uint8>(Width > 2 ? 2 : 0)}},
					.ResultType = static_cast<EMaterialProgramValueType>(Width - 1), .Inputs = {Sample}});
				Emitter.Output(static_cast<uint8>(Output.Id), bDecode
					? Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::DecodeNormalRG},
						.ResultType = EMaterialProgramValueType::Float3, .Inputs = {Selected}}) : Selected);
			}
		}
	}

	namespace
	{
		auto DescribeTextureSampleInput(const MIR::FInstruction& Opcode, int32 Index, EMaterialTextureReadMode Mode)
			-> FMaterialExpressionInputInfo
		{

			using Type = EMaterialProgramValueType;
			if (Index < 0) return {};
			const bool bCube = MIR::Matches(Opcode, MIR::ETexture::TextureSampleCube) || MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameterCube);
			const bool bParameter = MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameter2D) || MIR::Matches(Opcode, MIR::EAuthoring::TextureSampleParameterCube);
			const auto CoordinateType = bCube ? Type::Float3 : Type::Float2;
			if (!bParameter && Index == 0) return {"Texture", bCube ? Type::TextureCube : Type::Texture2D};
			switch (Index - (bParameter ? 0 : 1))
			{
			case 0: return {bCube ? "Direction" : "UV", CoordinateType};
			case 1: return {"Mip Value", Type::Float, Mode == EMaterialTextureReadMode::Level || Mode == EMaterialTextureReadMode::Bias};
			case 2: return {"DDX", CoordinateType, Mode == EMaterialTextureReadMode::Grad};
			case 3: return {"DDY", CoordinateType, Mode == EMaterialTextureReadMode::Grad};
			default: return {};
			}
		}

#if DURIN_WITH_EDITORONLY_DATA
		auto DescribeTextureSampleOutput(const MIR::FInstruction& Opcode, int32 Index) -> std::optional<FMaterialExpressionOutput>
		{
			const auto Outputs = GetMaterialSampleOutputs(Opcode);
			if (Index < 0 || static_cast<size_t>(Index) >= Outputs.size()) return {};
			const auto& Output = Outputs[Index];
			return FMaterialExpressionOutput{Output.Name, Output.Type, static_cast<uint8>(Output.Id)};
		}
#endif
	}

	auto DMaterialExpressionTextureSample2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Opcode, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Opcode, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameter2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Opcode, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameterCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Opcode, Index, ReadMode);
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionTextureSample2D::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Opcode, Index);
	}

	auto DMaterialExpressionTextureSampleCube::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Opcode, Index);
	}

	auto DMaterialExpressionTextureSampleParameter2D::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Opcode, Index);
	}

	auto DMaterialExpressionTextureSampleParameterCube::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Opcode, Index);
	}

#endif

	auto DMaterialExpressionTextureSample2D::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (ReadMode > EMaterialTextureReadMode::Grad) return Emitter.Fail("Texture read mode is unsupported.");
		const auto Coordinates = ResolveUV(Emitter, UV);
		const auto ResourceValue = Emitter.Resolve(Texture);
		uint32 Sample;
		if (const auto* Default = ResourceValue.GetTexture())
		{
			if (Default->Dimension != EMaterialTextureDimension::Texture2D) return Emitter.Fail("Texture2D sample requires a 2D resource.");
			const std::array White{1.f, 1.f, 1.f, 1.f};
			const std::array Black{0.f, 0.f, 0.f, 1.f};
			const std::array Normal{.5f, .5f, 1.f, 1.f};
			Sample = EmitTextureRead(Emitter, *this, MIR::InvalidIndex, Coordinates, Default->Fallback == EMaterialTextureFallback::White ? White
				: Default->Fallback == EMaterialTextureFallback::FlatRGNormal ? Normal : Black);
		}
		else
			Sample = EmitTextureRead(Emitter, *this, *ResourceValue.GetIndex(), Coordinates);
		EmitSampleOutputs(Emitter, Sample, Emitter.IsNormalTexture(ResourceValue));
	}

	auto DMaterialExpressionTextureSampleParameter2D::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (DefaultValue.Dimension != EMaterialTextureDimension::Texture2D || !DefaultValue.IsValid()) return Emitter.Fail("Texture sample parameter 2D requires a 2D declaration.");
		const auto Resource = Emitter.Parameter(Metadata.Name, EMaterialParameterType::Texture);
		Emitter.Output(static_cast<uint8>(EMaterialSampleOutput::Texture), Resource);
		if (ReadMode > EMaterialTextureReadMode::Grad) return Emitter.Fail("Texture read mode is unsupported.");
		const auto Coordinates = ResolveUV(Emitter, UV);
		const auto Sample = EmitTextureRead(Emitter, *this, Resource, Coordinates);
		EmitSampleOutputs(Emitter, Sample, TextureUsage == ETextureUsage::Normal);
	}

	auto DMaterialExpressionTextureSampleCube::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Coordinates = ResolveCubeDirection(Emitter, Direction);
		const auto Resource = Emitter.Resolve(Texture);
		uint32 Sample;
		if (const auto* Default = Resource.GetTexture())
		{
			if (Default->Dimension != EMaterialTextureDimension::TextureCube || Default->Fallback == EMaterialTextureFallback::FlatRGNormal)
				return Emitter.Fail("Cube sample requires a Cube resource and white/black fallback.");
			const std::array White{1.f,1.f,1.f,1.f}, Black{0.f,0.f,0.f,1.f};
			Sample = EmitTextureRead(Emitter, *this, MIR::InvalidIndex, Coordinates, Default->Fallback == EMaterialTextureFallback::White ? White : Black);
		}
		else Sample = EmitTextureRead(Emitter, *this, *Resource.GetIndex(), Coordinates);
		EmitSampleOutputs(Emitter, Sample, false);
	}

	auto DMaterialExpressionTextureSampleParameterCube::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (DefaultValue.Dimension != EMaterialTextureDimension::TextureCube || !DefaultValue.IsValid() || TextureUsage == ETextureUsage::Normal)
			return Emitter.Fail("Cube sample parameter requires a Cube declaration and white/black fallback.");
		const auto Resource = Emitter.Parameter(Metadata.Name, EMaterialParameterType::Texture, EMaterialTextureDimension::TextureCube);
		Emitter.Output(static_cast<uint8>(EMaterialSampleOutput::Texture), Resource);
		EmitSampleOutputs(Emitter, EmitTextureRead(Emitter, *this, Resource, ResolveCubeDirection(Emitter, Direction)), false);
	}

	auto DMaterialExpressionGetMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (AttributeIDs.empty() || AttributeIDs.size() > 64) return Emitter.Fail("Surface attribute output is not selected or exceeds its bound.");
		std::unordered_set<FGuid> Seen;
		for (const auto ID : AttributeIDs)
			if (!FMaterialAttributeDefinitionMap::Find(ID) || !Seen.insert(ID).second)
				return Emitter.Fail("Surface attribute output identity is unknown or duplicated.");
		const auto Index = Emitter.ResolveIndex(Surface);
		if (Index == MIR::InvalidIndex) return;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (IsSelected(Field.Property))
				Emitter.Output(uint32(Field.Property), Emitter.Attribute(Index, Field.Property));
	}

	auto DMaterialExpressionSetMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		std::map<EMaterialProperty, const FMaterialExpressionInput*> Assignments;
		for (const auto& Attribute : Attributes)
		{
			const auto Property = Attribute.GetProperty();
			if (!FMaterialAttributeDefinitionMap::Find(Property) || !Assignments.emplace(Property, &Attribute.Input).second)
				return Emitter.Fail("Surface override contains an invalid or duplicate attribute.");
		}
		const auto Prototype = AttributeAssignment(Emitter, &Surface);
		if (Prototype == MIR::InvalidIndex) return;
		Emitter.Output(0, Emitter.Aggregate(Prototype.value_or(MIR::InvalidIndex), [&](EMaterialProperty Property) {
			const auto It = Assignments.find(Property);
			return AttributeAssignment(Emitter, It == Assignments.end() ? nullptr : It->second);
		}));
	}
}
