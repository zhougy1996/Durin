#if DURIN_WITH_EDITOR
#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialExpressionIO.h"

namespace Durin::MIR
{

	auto FEmitter::SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
		std::span<const FMaterialExpressionInput> Inputs) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		const auto& Families = GetMaterialCustomOutputs();
		const auto Family = std::ranges::find(Families, Definition.FunctionName, &FMaterialCustomOutputDefinition::FunctionName);
		if (Family == Families.end() || Family->Outputs.data() != Definition.Outputs.data()
			|| Family->Outputs.size() != Definition.Outputs.size())
			return Fail(std::format("Unregistered custom output definition for {}.", Definition.FunctionName));
		if (Definition.Outputs.size() != Inputs.size())
			return Fail(std::format("Invalid custom output arity for {}.", Definition.FunctionName));
		auto& Roots = Builder.Module.CustomOutputs();
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
		{
			const auto& Slot = Definition.Outputs[Index];
			const auto& Input = Inputs[Index];
			const auto Value = Input.IsConnected() ? ResolveValue(Input) : nullptr;
			if (!Builder.Result.Diagnostics.empty()) return;
			if (!Value && Input.OutputIndex != 0) return Fail("Disconnected custom output has an output selector.");
			if (std::ranges::contains(Roots, Slot.Id, &FModule::FAttributeRoot::AttributeID))
				return Fail(std::format("Duplicate custom output {}.", Definition.FunctionName));
			auto& Root = Roots.emplace_back(FModule::FAttributeRoot{.AttributeID = Slot.Id, .Type = Slot.Semantics.Type,
				.LegalStages = Slot.Semantics.Stages, .Literal = Slot.DefaultValue});
			if (!Value) continue;
			const auto Actual = Value->GetSemantics();
			if (Actual.Type != Slot.Semantics.Type
				|| !MaterialStagesContain(Actual.Stages, Slot.Semantics.Stages))
				return Fail(std::format("{} requires {}.", Slot.Name, GetMaterialValueSemanticsName(Slot.Semantics)));
			const auto Bound = Builder.BindRoot(Value);
			if (!Bound) return;
			Root.ExpressionIndex = *Bound;
			Root.bExpression = true;
		}
	}

	auto FEmitter::Output(int32 Index, FExpressionValue Value) -> void
	{
		if (Index >= 0 && Value.IsValid(Builder.Module.GetValues()))
			Builder.Context->Current->second.Outputs.insert_or_assign(Index, std::move(Value));
	}

	auto FEmitter::Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue
	{
		return Builder.Resolve(Input);
	}

	auto FEmitter::InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> FValueRef
	{
		if (!std::isfinite(Default)) return Builder.Fail("Numeric input default must be finite.");
		if (Input.IsConnected()) return ResolveValue(Input);
		if (Input.OutputIndex != 0) return Builder.Fail("Disconnected numeric input has an output selector.");
		return Literal(std::span(&Default, 1));
	}

	// UE's numeric constructor pads wider vectors with zero and replicates scalars.
	auto FEmitter::CastNumericOperand(FValueRef Value, EMaterialProgramValueType Width) -> FValueRef
	{
		using Type = EMaterialProgramValueType;

		if (!Value) return {};
		const auto SourceType = Value->ResultType;
		if (SourceType >= Width || SourceType == Type::Float || Width > Type::Float4)
			return ValidCast(Value, Width);
		std::vector<FValueRef> Components(static_cast<size_t>(Width) + 1, Constant(0.f));
		for (uint8 Lane = 0; Lane <= static_cast<uint8>(SourceType); ++Lane)
			Components[Lane] = Channel(Value, Lane);
		const auto Make = Width == Type::Float3 ? MIR::EComposite::MakeFloat3 : MIR::EComposite::MakeFloat4;
		return Emit(FComposite{Width, Make}, std::span<const MIR::FValueRef>(Components));
	}

	auto FEmitter::Constant(float Value) -> FValueRef
	{
		return Literal(std::span(&Value, 1));
	}

	auto FEmitter::Channel(FValueRef Value, uint8 Lane) -> FValueRef
	{
		return Emit(FSwizzle{Durin::EMaterialProgramValueType::Float, 1, {Lane}}, {Value});
	}

	auto FEmitter::Vector2(FValueRef X, FValueRef Y) -> FValueRef
	{
		return Emit(FComposite{EMaterialProgramValueType::Float2, EComposite::MakeFloat2}, {X, Y});
	}

	auto FEmitter::Vector3(FValueRef X, FValueRef Y, FValueRef Z) -> FValueRef
	{
		return Emit(FComposite{EMaterialProgramValueType::Float3, EComposite::MakeFloat3}, {X, Y, Z});
	}

	auto FEmitter::UVChannel(uint32 Index) -> FValueRef
	{
		return Emit(FExternal{EMaterialProgramValueType::Float2, EExternal::UVChannel}, {Constant(static_cast<float>(Index))});
	}

	auto FEmitter::TransformDirection(FValueRef Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> FValueRef
	{
		return Emit(FTransform{EMaterialProgramValueType::Float3, ETransform::TransformDirection, {From, To}}, {Value});
	}

	auto FEmitter::LerpWithScalarWeight(FValueRef A, FValueRef B, FValueRef Alpha) -> FValueRef
	{
		if (!A || !B || !Alpha) return {};
		if (Alpha->ResultType != EMaterialProgramValueType::Float) return Builder.Fail("Lerp requires a scalar weight.");
		return Emit(FOperator{A->ResultType, EOperator::Lerp}, {A, B, Alpha});
	}

	auto FEmitter::UnaryArithmetic(EOperator Operation, FValueRef Input) -> FValueRef
	{
		if (!Input) return {};
		auto Type = Input->ResultType;
		if (Type > EMaterialProgramValueType::Float4) return Builder.Fail("Unary arithmetic requires a numeric operand.");
		if (Operation == EOperator::Length) Type = EMaterialProgramValueType::Float;
		if (Operation == EOperator::DecodeNormalRG) Type = EMaterialProgramValueType::Float3;
		return Emit(FOperator{Type, Operation}, {Input});
	}

	auto FEmitter::BinaryArithmetic(EOperator Operation, FValueRef Left, FValueRef Right) -> FValueRef
	{
		if (!Left || !Right) return {};
		const auto LeftType = Left->ResultType;
		const auto RightType = Right->ResultType;
		const auto Width = std::max(LeftType, RightType);
		using Type = EMaterialProgramValueType;
		if (Width > Type::Float4) return Builder.Fail("Binary arithmetic requires two numeric operands.");
		if (Operation == EOperator::Dot || Operation == EOperator::Cross)
		{
			const bool Cross = Operation == EOperator::Cross;
			if (Cross && LeftType != Type::Float3)
				return Builder.Fail("A vector product requires numeric inputs and Cross requires a Float3 first input.");
			return Emit(FOperator{Cross ? Type::Float3 : Type::Float, Operation}, {Left, CastNumericOperand(Right, LeftType)});
		}
		return Emit(FOperator{Width, Operation}, {CastNumericOperand(Left, Width), CastNumericOperand(Right, Width)});
	}

	auto FEmitter::TernaryArithmetic(EOperator Operation, FValueRef A, FValueRef B, FValueRef C) -> FValueRef
	{
		if (!A || !B || !C) return {};
		const auto ThirdType = C->ResultType;
		const auto Width = std::max({A->ResultType, B->ResultType, ThirdType});
		if (Width > EMaterialProgramValueType::Float4) return Builder.Fail("Ternary arithmetic requires three numeric operands.");
		return Emit(FOperator{Width, Operation}, {CastNumericOperand(A, Width), CastNumericOperand(B, Width), CastNumericOperand(C, Width)});
	}

	auto FEmitter::CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
		std::span<const FValueRef> Arguments) -> FValueRef
	{
		const auto Body = MaterialReload::LoadFunctionBody(Source);
		if (!Body) return Builder.Fail(Body.error());
		Signature.Body = *Body;
		FShaderFunctionCall Call(std::move(Signature));
		if (!Call.IsValid()) return Builder.Fail("Invalid native material shader function.");
		return Emit(std::move(Call), Arguments);
	}

	auto FEmitter::ResolveValue(const FMaterialExpressionInput& Input) -> FValueRef
	{
		const auto Ref = Resolve(Input).GetRef();
		if (!Ref) Fail("Expression input requires an emitted value.");
		return Ref;
	}

	auto FEmitter::ValidCast(FValueRef Code, EMaterialProgramValueType DestType) -> FValueRef
	{
		if (!Code) return {};
		if (!Builder.Module.GetValues().IndexOf(*Code)) return Builder.Fail("ValidCast requires an emitted value.");
		const auto SourceType = Code->ResultType;
		if (SourceType == DestType) return Code;
		if (!CanValidCast(SourceType, DestType)) return Builder.Fail("Expression input has an incompatible type.");
		if (SourceType == EMaterialProgramValueType::Float)
			return Emit(FComposite{DestType, static_cast<EComposite>(static_cast<uint8>(EComposite::Splat2) + static_cast<uint8>(DestType) - 1)}, {Code});
		return Emit(FSwizzle{DestType, static_cast<uint8>(static_cast<uint8>(DestType) + 1), {0, 1, 2, 3}}, {Code});
	}

	auto FEmitter::MakeAttributes(FAttributes Values) -> FExpressionValue
	{
		if (!Builder.Result.Diagnostics.empty()) return {};
		const auto Fields = FMaterialAttributeDefinitionMap::GetDefinitions();
		if (Values.size() != Fields.size()) return Builder.Fail("Incomplete material attributes.");
		for (const auto& Field : Fields)
		{
			const auto Input = Values[uint32(Field.Property)];
			if (!Input || Input->ResultType != Field.Semantics.Type)
				return Builder.Fail("Expression input has an incompatible type.");
			if (!MaterialStagesContain(Input->LegalStages, Field.Semantics.Stages))
				return Builder.Fail("Material attribute has an incompatible evaluation stage.");
		}
		return FExpressionValue(Builder.AttributeValues.emplace_back(std::move(Values)));
	}

	auto FEmitter::ResolveAttributes(const FMaterialExpressionInput& Input) -> const FAttributes*
	{
		const auto* Fields = Resolve(Input).GetAttributes();
		if (!Fields) Fail("Aggregate material output requires a Surface expression.");
		return Fields;
	}

	auto FEmitter::AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FExpressionValue
	{
		FAttributes Attributes;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto& Value = GetMaterialSurfaceOutputDefault(Defaults, Field.Property);
			const std::array Components{Value.X, Value.Y, Value.Z, Value.W};
			Attributes.push_back(Literal(std::span(Components).first(uint32(Field.Semantics.Type) + 1)));
		}
		return MakeAttributes(std::move(Attributes));
	}

	auto FEmitter::Emit(FValue&& Pending, std::span<const FValueRef> Inputs) -> FValueRef
	{
		if (!Builder.Result.Diagnostics.empty()) return {};
		auto Ref = Builder.Values.Emit(std::move(Pending), Inputs);
		return Ref ? *Ref : Builder.Fail(std::move(Ref.error()));
	}

	auto FEmitter::Literal(std::span<const float> Components) -> FValueRef
	{
		if (Components.empty() || Components.size() > 4) return Builder.Fail("Numeric input requires a default of one to four components.");
		FMaterialProgramLiteral Literal;
		const std::array Targets{&Literal.X, &Literal.Y, &Literal.Z, &Literal.W};
		for (size_t Index = 0; Index < Components.size(); ++Index) *Targets[Index] = Components[Index];
		return Emit(FConstant{static_cast<EMaterialProgramValueType>(Components.size() - 1), Literal});
	}

	auto FEmitter::Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension) -> FValueRef
	{
		auto& Result = Builder.Result;
		if (Name.IsNone()) return Builder.Fail("Parameter expression requires a name.");
		if (Dimension > EMaterialTextureDimension::TextureCube) return Builder.Fail("Texture parameter dimension is unsupported.");
		EMaterialProgramValueType ValueType;
		switch (Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		case EMaterialParameterType::Texture: ValueType = Dimension == EMaterialTextureDimension::TextureCube ? EMaterialProgramValueType::TextureCube : EMaterialProgramValueType::Texture2D; break;
		default: return Builder.Fail("Parameter expression has an unsupported type.");
		}
		const auto Ref = Emit(FParameter{ValueType, Type == EMaterialParameterType::Texture ? EParameter::TextureParameter : EParameter::Parameter, Name.ToString()});
		if (!Ref) return {};
		const auto& Id = Ref->Get<FParameter>().GetId();
		const auto Existing = std::ranges::find(Result.Parameters, Id, &FMaterialCompilerParameterDeclaration::Id);
		if (Existing != Result.Parameters.end() && (Existing->Type != Type || Existing->TextureDimension != Dimension)) return Builder.Fail("Parameter name has conflicting types.");
		if (Existing == Result.Parameters.end()) Result.Parameters.push_back({Id, Type, Dimension});
		if (Result.Parameters.size() > MaterialMaxParameterDefinitionCount) return Builder.Fail("Expression parameter count exceeds the bound.");
		return Ref;
	}

	auto FEmitter::CollectionParameter(
		const DMaterialParameterCollection& Collection, FGuid ParameterId) -> FValueRef
	{
		auto& Result = Builder.Result;
		if (!ParameterId.IsValid())
			return Builder.Fail("Collection parameter expression refers to a missing declaration.");
		const auto* Declaration = Collection.FindDeclaration(ParameterId);
		if (!Declaration)
			return Builder.Fail("Collection parameter expression refers to a missing declaration.");
		auto Layout = Collection.BuildLayout();
		if (!Layout)
			return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		const auto Existing = std::ranges::find(Result.Collections,
			Layout->CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
		if (Existing != Result.Collections.end() && !Existing->HasCompatibleSchema(*Layout))
			return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		if (Existing == Result.Collections.end())
		{
			if (Result.Collections.size() >= MaterialParameterCollectionMaxPerMaterial)
				return Builder.Fail("A material closure may reference at most four parameter collections.");
			Result.Collections.push_back(std::move(*Layout));
		}
		EMaterialProgramValueType ValueType;
		switch (Declaration->Type)
		{
		case EMaterialParameterType::Scalar: ValueType = EMaterialProgramValueType::Float; break;
		case EMaterialParameterType::Vector2: ValueType = EMaterialProgramValueType::Float2; break;
		case EMaterialParameterType::Vector: ValueType = EMaterialProgramValueType::Float3; break;
		case EMaterialParameterType::Vector4: ValueType = EMaterialProgramValueType::Float4; break;
		default: return Builder.Fail("Collection parameter expression refers to an invalid collection schema.");
		}
		return Emit(FCollectionParameter{ValueType, Collection.GetCollectionId(), ParameterId});
	}

	auto FEmitter::ResolveNumericInput(const FMaterialNumericInput& Stored, uint32 DefaultWidth) -> FValueRef
	{
		if (Stored.Constant.empty() || Stored.Constant.size() > 4
			|| (DefaultWidth && Stored.Constant.size() != DefaultWidth)
			|| !std::ranges::all_of(Stored.Constant,
				[](float Value) { return std::isfinite(Value); }))
			return Builder.Fail("Retained numeric default has an invalid width or non-finite component.");
		if (Stored.Connection.IsConnected()) return ResolveValue(Stored.Connection);
		if (Stored.Connection.OutputIndex != 0) return Builder.Fail("Disconnected numeric input has an output selector.");
		constexpr std::array<float, 4> Zero{};
		return Literal(Stored.UseConstant ? std::span<const float>(Stored.Constant) : std::span(Zero).first(DefaultWidth ? DefaultWidth : 1));
	}

	// Switches forward a value without emitting an instruction that would check its type.
	auto FEmitter::ResolveSwitchInput(const FMaterialNumericInput& DefaultValue,
		const FMaterialExpressionInput& Override) -> FValueRef
	{
		const auto Value = Override.IsConnected() || Override.OutputIndex != 0
			? ResolveValue(Override) : ResolveNumericInput(DefaultValue);
		if (Value && Value->ResultType > EMaterialProgramValueType::Float4)
			return Builder.Fail("Switch inputs must be numeric.");
		return Value;
	}

	auto FEmitter::StaticBool(FGuid DeclarationId, bool DefaultValue) -> FExpressionValue
	{
		if (!DeclarationId.IsValid()) return Builder.Fail("Parameter expression requires a valid parameter GUID.");
		const auto& Values = Builder.Environment.StaticBools;
		const auto Found = std::ranges::find(Values, DeclarationId, &FMaterialStaticBoolValue::DeclarationId);
		return Found == Values.end() ? DefaultValue : Found->Value;
	}

	auto FEmitter::StaticSwitch(const FMaterialExpressionInput& Condition,
		const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> FValueRef
	{
		const auto Selector = Resolve(Condition);
		const auto* StaticBool = Selector.GetStaticBool();
		if (!StaticBool) return Builder.Fail("Expression input has an incompatible type.");
		return ResolveSwitchInput(*StaticBool ? TrueValue : FalseValue);
	}

	auto FEmitter::QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> FValueRef
	{
		const bool bLow = Builder.Environment.Quality == EMaterialQualityLevel::Low;
		return ResolveSwitchInput(DefaultValue, bLow ? Low : High);
	}

	auto FEmitter::FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValueRef
	{
		const auto Level = Builder.Environment.FeatureLevel;
		const auto& Selected = Level == ERHIFeatureLevel::ES3_1 ? ES3_1 : Level == ERHIFeatureLevel::SM5 ? SM5 : SM6;
		return ResolveSwitchInput(DefaultValue, Selected);
	}

	auto FEmitter::Fail(std::string Message) -> void
	{
		Builder.Fail(std::move(Message));
	}

}
#endif
