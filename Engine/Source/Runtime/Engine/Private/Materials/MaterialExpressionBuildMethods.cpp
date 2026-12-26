#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialExpressionPins.h"
#include "Materials/MaterialParameterCollection.h"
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

	namespace
	{
		auto BuildUnaryNumericInput(MIR::FEmitter& Emitter, MIR::FInstruction Instruction, const FMaterialNumericInput& Input) -> void
		{
			const auto Value = Emitter.ResolveNumericInput(Input);
			if (Value == MIR::InvalidIndex) return;
			Emitter.Output(0, Emitter.Emit({.Instruction = Instruction, .ResultType = Emitter.GetNode(Value).ResultType, .Inputs = {Value}}));
		}
	}

	auto DMaterialExpressionVertexInterpolator::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildUnaryNumericInput(Emitter, MIR::FVertexInterpolator{}, Input);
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
		return Emitter.Output(0, Emitter.Literal(Components));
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

	auto DMaterialExpressionNumeric::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return GetNumericInputInfo(Index, {});
	}

	auto DMaterialExpressionNumeric::GetNumericInputInfo(int32 Index, std::initializer_list<std::string_view> Names,
		MaterialPins::FTypes Types, bool bAllowImplicitCast) const -> FMaterialExpressionInputInfo
	{
		if (Index < 0 || static_cast<uint32>(Index) >= GetAuthoredInputCount()) return {};
		const auto Name = static_cast<size_t>(Index) < Names.size() ? Names.begin()[Index] : std::string_view{"Value"};
		FMaterialExpressionInputInfo Input{.Name = Name, .bAllowImplicitCast = bAllowImplicitCast, .AcceptedTypes = Types};
		if (std::has_single_bit(Types)) Input.Type = EMaterialProgramValueType(std::countr_zero(Types));
		return Input;
	}

	auto DMaterialExpressionAdd::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Add, Left, Right));
	}

	auto DMaterialExpressionSubtract::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Subtract, Left, Right));
	}

	auto DMaterialExpressionMultiply::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Multiply, Left, Right));
	}

	auto DMaterialExpressionDivide::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Divide, Left, Right));
	}

	auto DMaterialExpressionMinimum::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Minimum, Left, Right));
	}

	auto DMaterialExpressionMaximum::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(A, ConstA);
		const auto Right = Emitter.InputDefaultFloat(B, ConstB);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Maximum, Left, Right));
	}

	auto DMaterialExpressionNegate::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildUnaryNumericInput(Emitter, MIR::FOperator{MIR::EOperator::Negate}, Input);
	}

	auto DMaterialExpressionOneMinus::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.UnaryArithmetic(MIR::EOperator::OneMinus, Emitter.InputDefaultFloat(Input, 0.f)));
	}

	namespace
	{
		auto BuildTrigonometric(MIR::FEmitter& Emitter, MIR::EOperator Operation,
			const FMaterialExpressionInput& Input, float Period) -> void
		{
			auto Angle = Emitter.ResolveIndex(Input);
			if (Period > 0.f)
			{
				const float Scale = TwoPi / Period;
				Angle = Emitter.BinaryArithmetic(MIR::EOperator::Multiply, Angle, Emitter.Constant(Scale));
			}
			Emitter.Output(0, Emitter.UnaryArithmetic(Operation, Angle));
		}
	}

	auto DMaterialExpressionSaturate::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.UnaryArithmetic(MIR::EOperator::Saturate, Emitter.ResolveIndex(Input)));
	}

	auto DMaterialExpressionNormalize::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.UnaryArithmetic(MIR::EOperator::Normalize, Emitter.ResolveIndex(VectorInput)));
	}

	auto DMaterialExpressionSine::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTrigonometric(Emitter, MIR::EOperator::Sine, Input, Period);
	}

	auto DMaterialExpressionCosine::Build(MIR::FEmitter& Emitter) const -> void
	{
		BuildTrigonometric(Emitter, MIR::EOperator::Cosine, Input, Period);
	}

	auto DMaterialExpressionDot::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(A);
		const auto Right = Emitter.ResolveIndex(B);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Dot, Left, Right));
	}

	auto DMaterialExpressionCross::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(A);
		const auto Right = Emitter.ResolveIndex(B);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Cross, Left, Right));
	}

	auto DMaterialExpressionLength::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.UnaryArithmetic(MIR::EOperator::Length, Emitter.ResolveIndex(Input)));
	}

	auto DMaterialExpressionDistance::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(A);
		const auto Right = Emitter.ResolveIndex(B);
		if (Left == MIR::InvalidIndex || Right == MIR::InvalidIndex) return;
		const auto Width = std::max(Emitter.GetNode(Left).ResultType, Emitter.GetNode(Right).ResultType);
		if (Width > EMaterialProgramValueType::Float4) return Emitter.Fail("Distance requires numeric inputs.");
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Distance}, .ResultType = EMaterialProgramValueType::Float,
			.Inputs = {Emitter.CastNumericOperand(Left, Width), Emitter.CastNumericOperand(Right, Width)}}));
	}

	auto DMaterialExpressionPow::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.ResolveIndex(Base);
		const auto Right = Emitter.InputDefaultFloat(Exponent, ConstExponent);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Pow, Left, Right));
	}

#define DURIN_BUILD_MATERIAL_UNARY(ClassName, OpcodeName) \
	auto ClassName::Build(MIR::FEmitter& Emitter) const -> void \
	{ \
		Emitter.Output(0, Emitter.UnaryArithmetic(MIR::EOperator::OpcodeName, Emitter.ResolveIndex(Input))); \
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
		const auto Left = Emitter.ResolveIndex(A);
		const auto Right = Emitter.ResolveIndex(B);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Fmod, Left, Right));
	}

	auto DMaterialExpressionStep::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Left = Emitter.InputDefaultFloat(Y, ConstY);
		const auto Right = Emitter.InputDefaultFloat(X, ConstX);
		Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Step, Left, Right));
	}

	auto DMaterialExpressionSmoothStep::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto MinValue = Emitter.InputDefaultFloat(Min, ConstMin);
		const auto MaxValue = Emitter.InputDefaultFloat(Max, ConstMax);
		const auto InputValue = Emitter.InputDefaultFloat(Value, ConstValue);
		Emitter.Output(0, Emitter.TernaryArithmetic(MIR::EOperator::SmoothStep, MinValue, MaxValue, InputValue));
	}

	auto DMaterialExpressionReflect::Build(MIR::FEmitter& Emitter) const -> void
	{
		auto I = Emitter.ResolveNumericInput(Incident);
		auto N = Emitter.ResolveNumericInput(Normal);
		if (I == MIR::InvalidIndex || N == MIR::InvalidIndex) return;
		using Type = EMaterialProgramValueType;
		const auto Width = std::max({Type::Float2, Emitter.GetNode(I).ResultType, Emitter.GetNode(N).ResultType});
		if (Width > Type::Float4) return Emitter.Fail("Reflect requires two vectors of equal width.");
		if (!Incident.Connection.IsConnected() && Emitter.GetNode(I).ResultType == Type::Float) I = Emitter.ValidCast(I, Width);
		if (!Normal.Connection.IsConnected() && Emitter.GetNode(N).ResultType == Type::Float) N = Emitter.ValidCast(N, Width);
		if (Emitter.GetNode(I).ResultType != Width || Emitter.GetNode(N).ResultType != Width)
			return Emitter.Fail("Reflect requires two vectors of equal width.");
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::Reflect}, .ResultType = Width, .Inputs = {I, N}}));
	}

	auto DMaterialExpressionClamp::Build(MIR::FEmitter& Emitter) const -> void
	{
		if (!Input.IsConnected()) return Emitter.Fail("Clamp requires a connected Input.");
		const auto Value = Emitter.ResolveIndex(Input);
		switch (ClampMode)
		{
		case EMaterialClampMode::Clamp:
		{
			const auto Lower = Emitter.InputDefaultFloat(Min, MinDefault);
			const auto Upper = Emitter.InputDefaultFloat(Max, MaxDefault);
			return Emitter.Output(0, Emitter.TernaryArithmetic(MIR::EOperator::Clamp, Value, Lower, Upper));
		}
		case EMaterialClampMode::ClampMin:
			return Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Maximum, Value, Emitter.InputDefaultFloat(Min, MinDefault)));
		case EMaterialClampMode::ClampMax:
			return Emitter.Output(0, Emitter.BinaryArithmetic(MIR::EOperator::Minimum, Value, Emitter.InputDefaultFloat(Max, MaxDefault)));
		}
		Emitter.Fail("Clamp has an invalid mode.");
	}

	auto DMaterialExpressionLerp::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto AValue = Emitter.InputDefaultFloat(A, ConstA);
		const auto BValue = Emitter.InputDefaultFloat(B, ConstB);
		const auto AlphaValue = Emitter.InputDefaultFloat(Alpha, ConstAlpha);
		Emitter.Output(0, Emitter.TernaryArithmetic(MIR::EOperator::Lerp, AValue, BValue, AlphaValue));
	}

	static auto ResolveScalar(MIR::FEmitter& Emitter, const FMaterialNumericInput& Input) -> uint32
	{
		return Emitter.ValidCast(Emitter.ResolveNumericInput(Input, 1), EMaterialProgramValueType::Float);
	}

	auto DMaterialExpressionMakeVector2::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EComposite::MakeFloat2, .ResultType = EMaterialProgramValueType::Float2,
			.Inputs = {ResolveScalar(Emitter, X), ResolveScalar(Emitter, Y)}}));
	}

	auto DMaterialExpressionMakeVector3::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = EMaterialProgramValueType::Float3,
			.Inputs = {ResolveScalar(Emitter, X), ResolveScalar(Emitter, Y), ResolveScalar(Emitter, Z)}}));
	}

	auto DMaterialExpressionMakeVector4::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EComposite::MakeFloat4, .ResultType = EMaterialProgramValueType::Float4,
			.Inputs = {ResolveScalar(Emitter, X), ResolveScalar(Emitter, Y), ResolveScalar(Emitter, Z), ResolveScalar(Emitter, W)}}));
	}

	auto DMaterialExpressionSplat2::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.ValidCast(ResolveScalar(Emitter, Input), EMaterialProgramValueType::Float2));
	}

	auto DMaterialExpressionSplat3::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.ValidCast(ResolveScalar(Emitter, Input), EMaterialProgramValueType::Float3));
	}

	auto DMaterialExpressionSplat4::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.ValidCast(ResolveScalar(Emitter, Input), EMaterialProgramValueType::Float4));
	}

	auto DMaterialExpressionBlendNormalsRNM::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FOperator{MIR::EOperator::BlendNormalsRNM},
			.ResultType = EMaterialProgramValueType::Float3,
			.Inputs = {Emitter.ResolveNumericInput(Base, 3), Emitter.ResolveNumericInput(Detail, 3)}}));
	}

	static auto ResolveAttribute(MIR::FEmitter& Emitter, const FMaterialAttributeDefinition& Field,
		const FMaterialExpressionInput* Input) -> uint32
	{
		if (Input && Input->IsConnected())
		{
			const auto Value = Emitter.ResolveIndex(*Input);
			return MaterialAttributeAllowsImplicitCast(Field.Property) ? Emitter.ValidCast(Value, Field.Semantics.Type) : Value;
		}
		if (Input && Input->OutputIndex != 0) Emitter.Fail("Disconnected attribute input has an output selector.");
		return Emitter.Emit({.Instruction = MIR::FConstant{Field.DefaultValue}, .ResultType = Field.Semantics.Type});
	}

	auto DMaterialExpressionMakeMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		MIR::FAttributes Values;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			Values.push_back(ResolveAttribute(Emitter, Field, GetExpressionInputForProperty(Field.Property)));
		Emitter.Output(0, Emitter.MakeAttributes(std::move(Values)));
	}

	auto DMaterialExpressionBlendMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto* Left = Emitter.ResolveAttributes(A).GetAttributes();
		const auto* Right = Emitter.ResolveAttributes(B).GetAttributes();
		if (!Left || !Right) return;
		const auto Weight = ResolveScalar(Emitter, Alpha);
		if (Weight == MIR::InvalidIndex) return;
		MIR::FAttributes Values;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto Slot = uint32(Field.Property);
			Values.push_back(Emitter.TernaryArithmetic(MIR::EOperator::Lerp,
				(*Left)[Slot], (*Right)[Slot], Weight));
		}
		Emitter.Output(0, Emitter.MakeAttributes(std::move(Values)));
	}

#if DURIN_WITH_EDITORONLY_DATA
	namespace
	{
		// The graph canvas displays the default compile environment (High quality, SM5).
		auto GetMaterialSwitchPreviewSlot(const DMaterialExpression& Expression) -> std::optional<uint32>
		{
			if (const auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&Expression))
			{
				const auto* Condition = Cast<DMaterialExpressionStaticBool>(Switch->Condition.Expression.Get());
				return Condition && Condition->DefaultValue ? 2u : 1u;
			}
			if (const auto* Switch = Cast<DMaterialExpressionQualitySwitch>(&Expression))
				return Switch->High.IsConnected() ? 2u : 0u;
			if (const auto* Switch = Cast<DMaterialExpressionFeatureLevelSwitch>(&Expression))
				return Switch->SM5.IsConnected() ? 2u : 0u;
			return {};
		}

		// Share a traversal across operand-typed arithmetic and Append so cycles and shared subgraphs stay bounded.
		auto GetDerivedNumericOutput(const DMaterialExpression& Root, int32 Index)
			-> std::optional<FMaterialExpressionOutput>
		{
			if (Index != 0) return {};
			using Type = EMaterialProgramValueType;
			std::unordered_map<const DMaterialExpression*, uint32> Widths;
			const auto Width = [&](auto&& Self, const DMaterialExpression& Expression, uint32 Depth) -> uint32 {
				if (Depth >= MaterialProgramMaxDepth) return 5;
				if (const auto It = Widths.find(&Expression); It != Widths.end()) return It->second;
				Widths.emplace(&Expression, 5);
				const bool IsAppend = Cast<DMaterialExpressionAppendVector>(&Expression) != nullptr;
				uint32 Result = IsAppend ? 0 : Cast<DMaterialExpressionReflect>(&Expression) ? 2 : 1;
				const auto Selected = GetMaterialSwitchPreviewSlot(Expression);
				for (uint32 Slot = 0; Slot < Expression.GetAuthoredInputCount(); ++Slot)
				{
					if (Selected && Slot != *Selected) continue;
					const auto* Input = Expression.GetInput(Slot);
					if (!Input || !Expression.GetInputInfo(Slot).bActive) continue;
					if (!Input->IsConnected())
					{
						if (const auto* Numeric = Expression.FindNumericInput(*Input); Numeric && Numeric->UseConstant)
							Result = std::max(Result, static_cast<uint32>(Numeric->Constant.size()));
						continue;
					}
					const auto* Source = Input->Expression.Get();
					uint32 Operand = 5;
					if (Cast<DMaterialExpressionOperandArithmetic>(Source) || Cast<DMaterialExpressionAppendVector>(Source))
					{
						if (Input->OutputIndex == 0) Operand = Self(Self, *Source, Depth + 1);
					}
					else
					{
						for (int32 Ordinal = 0; const auto Output = Source->GetOutput(Ordinal); ++Ordinal)
						{
							if (Output->StoredIndex.value_or(Ordinal) != Input->OutputIndex) continue;
							if (Output->Type <= Type::Float4) Operand = uint32(Output->Type) + 1;
							break;
						}
					}
					Result = IsAppend ? Result + Operand : std::max(Result, Operand);
					if (Result > 4) return 5;
				}
				return Widths[&Expression] = IsAppend ? std::max(2u, Result) : Result;
			};
			const auto Components = Width(Width, Root, 0);
			const auto Fallback = Cast<DMaterialExpressionAppendVector>(&Root) ? Type::Float2 : Type::Float;
			return FMaterialExpressionOutput{.Name = {}, .Type = Components <= 4 ? Type(Components - 1) : Fallback};
		}
	}

	auto DMaterialExpressionOperandArithmetic::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return GetDerivedNumericOutput(*this, Index);
	}

	auto DMaterialExpressionAppendVector::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return GetDerivedNumericOutput(*this, Index);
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

	#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionComponentMask::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		const auto Count = std::ranges::count(GetChannels(), true);
		return SingleMaterialOutput(Index, Count ? static_cast<EMaterialProgramValueType>(Count - 1) : EMaterialProgramValueType::Float);
	}
#endif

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
		const auto Type = GetReadType();
		if (!Type) return Emitter.Fail("Custom data reads require one to four components.");
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FCustomDataRead{DataIndex, MIR::ECustomData::PrimitiveCustomData},
			.ResultType = *Type}));
	}

	auto DMaterialExpressionInstanceCustomData::Build(MIR::FEmitter& Emitter) const -> void
	{
		const auto Type = GetReadType();
		if (!Type) return Emitter.Fail("Custom data reads require one to four components.");
		Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FCustomDataRead{DataIndex, MIR::ECustomData::InstanceCustomData},
			.ResultType = *Type}));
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
		Emitter.Output(0, Emitter.StaticSwitch(Condition, FalseValue, TrueValue));
	}

	auto DMaterialExpressionQualitySwitch::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.QualitySwitch(DefaultValue, Low, High));
	}

	auto DMaterialExpressionFeatureLevelSwitch::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.Output(0, Emitter.FeatureLevelSwitch(DefaultValue, ES3_1, SM5, SM6));
	}

	namespace
	{
		auto BuildTransform(MIR::FEmitter& Emitter, MIR::ETransform Operation,
			const FMaterialNumericInput& Input, EMaterialCoordinateSpace Source,
			EMaterialCoordinateSpace Destination) -> void
		{
			Emitter.Output(0, Emitter.Emit({.Instruction = MIR::FTransform{Operation, {Source, Destination}},
				.ResultType = EMaterialProgramValueType::Float3, .Inputs = {Emitter.ResolveNumericInput(Input, 3)}}));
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
		return Emitter.Output(0, Emitter.Emit({.Instruction = MIR::EExternal::UVChannel,
			.ResultType = EMaterialProgramValueType::Float2, .Inputs = {ResolveScalar(Emitter, Channel)}}));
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
				: UV.UseConstant ? Emitter.Literal(UV.Constant) : Emitter.UVChannel(0);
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
			for (const auto& Output : GetMaterialSampleOutputs(FMaterialExpressionTextureSample{EMaterialTextureDimension::Texture2D, false}))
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
		auto DescribeTextureSampleInput(FMaterialExpressionTextureSample Sample, int32 Index, EMaterialTextureReadMode Mode)
			-> FMaterialExpressionInputInfo
		{

			using Type = EMaterialProgramValueType;
			if (Index < 0) return {};
			const bool bCube = Sample.Dimension == EMaterialTextureDimension::TextureCube;
			const bool bParameter = Sample.bParameter;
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
		auto DescribeTextureSampleOutput(FMaterialExpressionTextureSample Sample, int32 Index) -> std::optional<FMaterialExpressionOutput>
		{
			const auto Outputs = GetMaterialSampleOutputs(Sample);
			if (Index < 0 || static_cast<size_t>(Index) >= Outputs.size()) return {};
			const auto& Output = Outputs[Index];
			return FMaterialExpressionOutput{Output.Name, Output.Type, static_cast<uint8>(Output.Id)};
		}
#endif
	}

	auto DMaterialExpressionTextureSample2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameter2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameterCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionTextureSample2D::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Sample, Index);
	}

	auto DMaterialExpressionTextureSampleCube::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Sample, Index);
	}

	auto DMaterialExpressionTextureSampleParameter2D::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Sample, Index);
	}

	auto DMaterialExpressionTextureSampleParameterCube::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		return DescribeTextureSampleOutput(Sample, Index);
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
		else if (const auto* Index = ResourceValue.GetIndex()) Sample = EmitTextureRead(Emitter, *this, *Index, Coordinates);
		else return Emitter.Fail("Texture2D sample requires a 2D resource.");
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
		else if (const auto* Index = Resource.GetIndex()) Sample = EmitTextureRead(Emitter, *this, *Index, Coordinates);
		else return Emitter.Fail("Cube sample requires a Cube resource.");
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
		const auto* Values = Emitter.ResolveAttributes(Surface).GetAttributes();
		if (!Values) return;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (IsSelected(Field.Property))
				Emitter.Output(uint32(Field.Property), (*Values)[uint32(Field.Property)]);
	}

	auto DMaterialExpressionSetMaterialAttributes::Build(MIR::FEmitter& Emitter) const -> void
	{
		std::array<const FMaterialExpressionInput*, MaterialProgramMaxNodeInputCount> Assignments{};
		bool HasOverrides = false;
		for (const auto& Attribute : Attributes)
		{
			const auto* Field = FMaterialAttributeDefinitionMap::Find(Attribute.AttributeID);
			if (!Field || Assignments[uint32(Field->Property)])
				return Emitter.Fail("Surface override contains an invalid or duplicate attribute.");
			if (!Attribute.Input.IsConnected() && Attribute.Input.OutputIndex != 0)
				return Emitter.Fail("Disconnected attribute input has an output selector.");
			HasOverrides |= Attribute.Input.IsConnected();
			Assignments[uint32(Field->Property)] = &Attribute.Input;
		}
		if (!Surface.IsConnected() && Surface.OutputIndex != 0)
			return Emitter.Fail("Disconnected attribute input has an output selector.");
		const auto Prototype = Surface.IsConnected() ? Emitter.ResolveAttributes(Surface) : MIR::FValue{};
		const auto* Base = Prototype.GetAttributes();
		if (Base && !HasOverrides) return Emitter.Output(0, Prototype);
		MIR::FAttributes Values;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto Slot = uint32(Field.Property);
			const auto* Input = Assignments[Slot];
			Values.push_back(Base && (!Input || !Input->IsConnected()) ? (*Base)[Slot] : ResolveAttribute(Emitter, Field, Input));
		}
		Emitter.Output(0, Emitter.MakeAttributes(std::move(Values)));
	}
}
