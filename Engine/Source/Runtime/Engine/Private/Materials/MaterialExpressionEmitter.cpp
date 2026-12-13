#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialCustomOutput.h"
#include "MaterialShaderReload.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"

namespace Durin::MIR
{
	auto FEmitter::IsCompilingMaterial() const -> bool { return Builder.bCompileReachableOnly; }

	auto FEmitter::SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
		std::span<const std::optional<FValue>> Args) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		const auto Families = GetMaterialCustomOutputs();
		const auto Family = std::ranges::find(Families, Definition.FunctionName, &FMaterialCustomOutputDefinition::FunctionName);
		if (Family == Families.end() || Family->Outputs.data() != Definition.Outputs.data()
			|| Family->Outputs.size() != Definition.Outputs.size())
			return Fail(std::format("Unregistered custom output definition for {}.", Definition.FunctionName));
		if (Definition.Outputs.size() != Args.size())
			return Fail(std::format("Invalid custom output arity for {}.", Definition.FunctionName));
		auto& IR = Builder.Result.IR;
		for (size_t Index = 0; Index < Args.size(); ++Index)
		{
			const auto& Slot = Definition.Outputs[Index];
			if (std::ranges::contains(IR.CustomOutputRoots, Slot.Id, &FModule::FAttributeRoot::AttributeID))
				return Fail(std::format("Duplicate custom output {}.", Definition.FunctionName));
			auto& Root = IR.GetCustomOutput(Slot.Id);
			if (!Args[Index]) continue;
			const auto* Value = Args[Index]->GetIndex();
			if (!Value || *Value >= IR.Nodes.size()) return Fail("Custom output requires an emitted numeric value.");
			const auto Actual = GetNode(*Value).GetSemantics();
			if (Actual.Type != Slot.Semantics.Type
				|| !MaterialStagesContain(Actual.Stages, Slot.Semantics.Stages))
				return Fail(std::format("{} requires {}.", Slot.Name, GetMaterialValueSemanticsName(Slot.Semantics)));
			Root.bExpression = true;
			Root.ExpressionIndex = *Value;
		}
	}

	auto FEmitter::Output(int32 Index, FValue Value) -> void
	{
		if (!Builder.Result.Diagnostics.empty()) return;
		if (Index < 0) return Fail("Expression Build registered a negative output index.");
		if (const auto* Node = Value.GetIndex(); Node && *Node >= Builder.Result.IR.Nodes.size())
			return Fail("Expression Build registered an invalid IR index.");
		if (!Builder.Values.emplace(FGraphBuilderImpl::FOutputKey{ExpressionId, Index}, Value).second)
			Fail("Expression Build registered an output more than once.");
	}

	auto FEmitter::Resolve(const FMaterialExpressionInput& Input) -> FValue
	{
		return Builder.Resolve(Input);
	}

	auto FEmitter::InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> uint32
	{
		if (!std::isfinite(Default)) return Builder.Fail("Numeric input default must be finite.");
		if (Input.IsConnected()) return ResolveIndex(Input);
		if (Input.OutputIndex != 0) return Builder.Fail("Disconnected numeric input has an output selector.");
		return Literal(std::span(&Default, 1));
	}

	auto FEmitter::ResolveIndex(const FMaterialExpressionInput& Input) -> uint32
	{
		return Builder.ResolveIndex(Input);
	}

	auto FEmitter::ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32
	{
		return Builder.ValidCast(Code, DestType);
	}

	// UE's numeric constructor pads wider vectors with zero and replicates scalars.
	auto FEmitter::CastNumericOperand(uint32 Value, EMaterialProgramValueType Width) -> uint32
	{
		using Type = EMaterialProgramValueType;

		const auto& Source = GetNode(Value);
		const auto SourceType = Source.ResultType;
		if (SourceType >= Width || SourceType == Type::Float || Width > Type::Float4)
			return ValidCast(Value, Width);
		std::vector<uint32> Components(static_cast<size_t>(Width) + 1, Constant(0.f));
		for (uint8 Lane = 0; Lane <= static_cast<uint8>(SourceType); ++Lane)
			Components[Lane] = Channel(Value, Lane);
		const auto Make = Width == Type::Float3 ? MIR::FInstruction{MIR::EComposite::MakeFloat3} : MIR::FInstruction{MIR::EComposite::MakeFloat4};
		return Emit({.Instruction = Make, .ResultType = Width, .Inputs = std::move(Components)});
	}

	auto FEmitter::Constant(float Value) -> uint32
	{
		return Literal(std::span(&Value, 1));
	}

	auto FEmitter::Channel(uint32 Value, uint8 Lane) -> uint32
	{
		return Emit({.Instruction = FSwizzle{1, {Lane}}, .Inputs = {Value}});
	}

	auto FEmitter::Vector2(uint32 X, uint32 Y) -> uint32
	{
		return Emit({.Instruction = EComposite::MakeFloat2, .ResultType = EMaterialProgramValueType::Float2, .Inputs = {X, Y}});
	}

	auto FEmitter::Vector3(uint32 X, uint32 Y, uint32 Z) -> uint32
	{
		return Emit({.Instruction = EComposite::MakeFloat3, .ResultType = EMaterialProgramValueType::Float3, .Inputs = {X, Y, Z}});
	}

	auto FEmitter::UVChannel(uint32 Index) -> uint32
	{
		return Emit({.Instruction = EExternal::UVChannel, .ResultType = EMaterialProgramValueType::Float2,
			.Inputs = {Constant(static_cast<float>(Index))}});
	}

	auto FEmitter::TransformDirection(uint32 Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> uint32
	{
		return Emit({.Instruction = FTransform{ETransform::TransformDirection, {From, To}},
			.ResultType = EMaterialProgramValueType::Float3, .Inputs = {Value}});
	}

	auto FEmitter::LerpWithScalarWeight(uint32 A, uint32 B, uint32 Alpha) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || Alpha == InvalidIndex) return InvalidIndex;
		if (GetNode(Alpha).ResultType != EMaterialProgramValueType::Float) return Builder.Fail("Lerp requires a scalar weight.");
		return Emit({.Instruction = FOperator{EOperator::Lerp}, .ResultType = GetNode(A).ResultType, .Inputs = {A, B, Alpha}});
	}

	auto FEmitter::UnaryArithmetic(EOperator Operation, uint32 Input) -> uint32
	{
		if (Input == InvalidIndex) return InvalidIndex;
		auto Type = GetNode(Input).ResultType;
		if (Type > EMaterialProgramValueType::Float4) return Builder.Fail("Unary arithmetic requires a numeric operand.");
		if (Operation == EOperator::Length) Type = EMaterialProgramValueType::Float;
		if (Operation == EOperator::DecodeNormalRG) Type = EMaterialProgramValueType::Float3;
		return Emit({.Instruction = FOperator{Operation}, .ResultType = Type, .Inputs = {Input}});
	}

	auto FEmitter::BinaryArithmetic(EOperator Operation, uint32 Left, uint32 Right) -> uint32
	{
		if (Left == InvalidIndex || Right == InvalidIndex) return InvalidIndex;
		const auto LeftType = GetNode(Left).ResultType;
		const auto RightType = GetNode(Right).ResultType;
		const auto Width = std::max(LeftType, RightType);
		using Type = EMaterialProgramValueType;
		if (Width > Type::Float4) return Builder.Fail("Binary arithmetic requires two numeric operands.");
		if (Operation == EOperator::Dot || Operation == EOperator::Cross)
		{
			const bool Cross = Operation == EOperator::Cross;
			if (Cross && LeftType != Type::Float3)
				return Builder.Fail("A vector product requires numeric inputs and Cross requires a Float3 first input.");
			return Emit({.Instruction = FOperator{Operation}, .ResultType = Cross ? Type::Float3 : Type::Float,
				.Inputs = {Left, CastNumericOperand(Right, LeftType)}});
		}
		uint8 BroadcastMask = 0;
		if ((Operation == EOperator::Multiply || Operation == EOperator::Divide) && Width != Type::Float)
		{
			if (LeftType == Type::Float) BroadcastMask |= 1;
			if (RightType == Type::Float) BroadcastMask |= 2;
		}
		return Emit({.Instruction = FOperator{Operation}, .ResultType = Width, .ScalarBroadcastMask = BroadcastMask,
			.Inputs = {CastNumericOperand(Left, Width), CastNumericOperand(Right, Width)}});
	}

	auto FEmitter::TernaryArithmetic(EOperator Operation, uint32 A, uint32 B, uint32 C) -> uint32
	{
		if (A == InvalidIndex || B == InvalidIndex || C == InvalidIndex) return InvalidIndex;
		const auto ThirdType = GetNode(C).ResultType;
		const auto Width = std::max({GetNode(A).ResultType, GetNode(B).ResultType, ThirdType});
		if (Width > EMaterialProgramValueType::Float4) return Builder.Fail("Ternary arithmetic requires three numeric operands.");
		return Builder.Emit({.Instruction = FOperator{Operation}, .ResultType = Width,
			.Inputs = {CastNumericOperand(A, Width), CastNumericOperand(B, Width), CastNumericOperand(C, Width)}});
	}

	auto FEmitter::FunctionInput(FGuid PortId) -> FValue
	{
		return Builder.FunctionInput(PortId);
	}

	auto FEmitter::FunctionOutput(FGuid PortId, const FMaterialExpressionInput& Source) -> FValue
	{
		return Builder.FunctionOutput(PortId, Source);
	}

	auto FEmitter::FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void
	{
		Builder.FunctionCall(Call, *this);
	}

	auto FEmitter::Aggregate(uint32 Prototype, const FAttributeAssignment& Assignment) -> uint32
	{
		return Builder.Aggregate(Prototype, Assignment);
	}

	auto FEmitter::Attribute(uint32 Aggregate, EMaterialProperty Property) -> uint32
	{
		return Builder.Attribute(Aggregate, Property);
	}

	auto FEmitter::CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
		std::span<const uint32> Arguments) -> uint32
	{
		const auto Body = MaterialReload::LoadFunctionBody(Source);
		if (!Body) return Builder.Fail(Body.error());
		Signature.Body = *Body;
		return CallShaderFunction(FShaderFunctionCall(std::move(Signature)), Arguments);
	}

	auto FEmitter::CallShaderFunction(const FShaderFunctionCall& Function, std::span<const uint32> Arguments) -> uint32
	{
		if (!Function.IsValid()) return Builder.Fail("Invalid native material shader function.");
		return Emit({.Instruction = Function, .ResultType = Function.GetDefinition().Result.Type,
			.Inputs = std::vector<uint32>(Arguments.begin(), Arguments.end())});
	}

	auto FEmitter::Emit(FNode Node) -> uint32
	{
		return Builder.Emit(std::move(Node));
	}

	auto FEmitter::Literal(std::span<const float> Components) -> uint32
	{
		return Builder.Literal(Components);
	}

	auto FEmitter::Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension) -> uint32
	{
		return Builder.Parameter(Name, Type, Dimension);
	}

	auto FEmitter::CollectionParameter(
		const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32
	{
		return Builder.CollectionParameter(Collection, ParameterId);
	}

	auto FEmitter::Numeric(FInstruction Instruction, EMaterialProgramValueType Type,
		std::initializer_list<FMaterialNumericInputView> Inputs) -> uint32
	{
		return Builder.Numeric(std::move(Instruction), Type, Inputs);
	}

	auto FEmitter::Transform(ETransform Operation,
		const FMaterialNumericInput& Input, EMaterialCoordinateSpace Source,
		EMaterialCoordinateSpace Destination) -> uint32
	{
		return Builder.Transform(Operation, Input, Source, Destination);
	}

	auto FEmitter::StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue
	{
		return Builder.StaticBool(DeclarationId, DefaultValue);
	}

	auto FEmitter::ResolveNumericInput(const FMaterialNumericInput& Input) -> uint32
	{
		return Builder.ResolveNumericInput(Input);
	}

	auto FEmitter::StaticSwitch(const FMaterialExpressionInput& Condition,
		const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> FValue
	{
		return Builder.StaticSwitch(Condition, FalseValue, TrueValue);
	}

	auto FEmitter::QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> FValue
	{
		return Builder.QualitySwitch(DefaultValue, Low, High);
	}

	auto FEmitter::FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue
	{
		return Builder.FeatureLevelSwitch(DefaultValue, ES3_1, SM5, SM6);
	}

	auto FEmitter::Coordinates() -> uint32
	{
		return Builder.Coordinates();
	}

	auto FEmitter::IsNormalTexture(FValue Value) const -> bool
	{
		if (const auto* Default = Value.GetTexture()) return Default->Fallback == EMaterialTextureFallback::FlatRGNormal;
		const auto Index = *Value.GetIndex();
		if (Index >= Builder.Result.IR.Nodes.size()) return false;
		const auto& Node = GetNode(Index);
		if (!MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter)) return false;
		const auto Usage = Builder.Shared->TextureUsages.find(FName(std::get<FParameter>(Node.Instruction).Name));
		return Usage != Builder.Shared->TextureUsages.end() && Usage->second == ETextureUsage::Normal;
	}

	auto FEmitter::Fail(std::string Message, FGuid PortId) -> void
	{
		Builder.Fail(std::move(Message), PortId);
	}

	auto FEmitter::GetNode(uint32 Index) const -> const FNode&
	{
		return Builder.GetNode(Index);
	}

}
