#include "MaterialExpressionGraphBuilder.h"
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
			if (Actual.Type != Slot.Semantics.Type || Actual.Kind != Slot.Semantics.Kind || Actual.Space != Slot.Semantics.Space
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

	auto FEmitter::Emit(FNode Node) -> uint32
	{
		return Builder.Emit(std::move(Node));
	}

	auto FEmitter::Literal(std::span<const float> Components,
		EMaterialSpatialKind Kind, EMaterialCoordinateSpace Space) -> uint32
	{
		return Builder.Literal(Components, Kind, Space);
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

	auto FEmitter::StaticSwitch(const FMaterialExpressionInput& Condition,
		EMaterialProgramValueType Type, const FMaterialNumericInput& FalseValue,
		const FMaterialNumericInput& TrueValue) -> FValue
	{
		return Builder.StaticSwitch(Condition, Type, FalseValue, TrueValue);
	}

	auto FEmitter::QualitySwitch(EMaterialProgramValueType Type,
		const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
		const FMaterialExpressionInput& High) -> FValue
	{
		return Builder.QualitySwitch(Type, DefaultValue, Low, High);
	}

	auto FEmitter::FeatureLevelSwitch(EMaterialProgramValueType Type,
		const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
		const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue
	{
		return Builder.FeatureLevelSwitch(Type, DefaultValue, ES3_1, SM5, SM6);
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
