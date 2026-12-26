#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialFunction.h"

namespace Durin
{
	auto DMaterialExpressionFunctionInput::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.FunctionInput(Port.Id));
	}

	auto DMaterialExpressionFunctionOutput::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.FunctionOutput(Port.Id, Source));
	}

	auto DMaterialExpressionFunctionCall::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.FunctionCall(*this);
	}

	// Local validation sees a function boundary as a typed input. No callee body is required.
	auto MIR::FGraphBuilderImpl::ValidationInput(EMaterialProgramValueType Type, EMaterialEvaluationStage Stages) -> uint32
	{
		check(ValidationMode);
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		auto [It, Inserted] = ValidationInputs.try_emplace(std::pair{Type, Stages}, InvalidIndex);
		if (!Inserted) return It->second;
		if (Type == EMaterialProgramValueType::MaterialAttributes)
		{
			It->second = Aggregate(InvalidIndex, [&](EMaterialProperty Output) -> std::optional<uint32> {
				const auto Field = GetMaterialSurfaceOutputSemantics(Output);
				return ValidationInput(Field.Type, Field.Stages);
			});
			return It->second;
		}
		if (Result.IR.Nodes.size() >= MaterialFunctionMaxExpandedNodes)
			return Fail("Function input exceeds the expanded IR node bound.");
		It->second = static_cast<uint32>(Result.IR.Nodes.size());
		Result.IR.Nodes.push_back({.Instruction = EAuthoring::FunctionInput, .ResultType = Type, .LegalStages = Stages});
		Depths.push_back(1);
		return It->second;
	}

	auto MIR::FGraphBuilderImpl::ValidateFunction(std::span<DMaterialExpression* const> Expressions,
		EMaterialFunctionValidationMode Mode) -> FMaterialProgramValidationResult
	{
		const auto Signature = DeriveMaterialFunctionSignature(Expressions);
		auto Validation = ValidateMaterialFunctionSignature(Signature);
		if (!Validation) return Validation;
		MIR::FGraphBuilderImpl Context(Expressions);
		Context.ValidationMode = Mode;
		Context.Signature = &Signature;
		for (auto* Expression : Context.Expressions)
			if (Cast<DMaterialExpressionParameter>(Expression))
				Context.Fail("Functions cannot declare material parameters.");
		Context.BuildAllExpressions();
		auto Built = Context.Finish({});
		return {.bSucceeded = static_cast<bool>(Built), .Diagnostics = std::move(Built.Diagnostics)};
	}

	auto MIR::FGraphBuilderImpl::FunctionInput(FGuid PortId) -> MIR::FValue
	{
		if (!Signature) return Fail("Function input terminal has no owning invocation.");
		const auto Port = std::ranges::find(Signature->Inputs, PortId, &FMaterialFunctionPort::Id);
		if (Port == Signature->Inputs.end()) return Fail("Function input terminal has no matching declaration.");
		if (ValidationMode)
		{
			if ((Port->Type == EMaterialProgramValueType::Texture2D || Port->Type == EMaterialProgramValueType::TextureCube)
				&& Port->Default.Kind == EMaterialFunctionDefaultKind::Texture)
				return MIR::FTextureDefault{Port->Default.TextureFallback, Port->Type == EMaterialProgramValueType::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
			return ValidationInput(Port->Type, Port->Constraint.Stages);
		}
		if (const auto Bound = BoundInputs.find(PortId); Bound != BoundInputs.end())
		{
			if (const auto Index = Bound->second.GetIndex(); Index
				&& !MatchesMaterialFunctionValueConstraint(
					GetNode(*Index).GetSemantics(), Port->Constraint))
				return Fail("Function binding does not satisfy its evaluation stage constraint.", PortId);
			return Bound->second;
		}
		if (Port->bRequired)
		{
			if (!bFunctionPreview) return Fail("Required function input has no binding.");
			const auto Value = FunctionPreviewInput(Port->Type);
			BoundInputs.emplace(PortId, Value);
			return Value;
		}
		if (PortStack.size() >= MaterialFunctionMaxInputs || std::ranges::contains(PortStack, PortId))
			return Fail("Function input defaults contain a cycle.");
		PortStack.push_back(PortId);
		MIR::FValue Value;
		const auto& Default = Port->Default;
		switch (Default.Kind)
		{
		case EMaterialFunctionDefaultKind::Numeric:
		{
			const std::array Components{Default.Numeric.X, Default.Numeric.Y, Default.Numeric.Z, Default.Numeric.W};
			if (Port->Type > EMaterialProgramValueType::Float4) { Fail("Numeric function default has a non-numeric type."); break; }
			Value = Literal(std::span(Components).first(static_cast<size_t>(Port->Type) + 1));
			break;
		}
		case EMaterialFunctionDefaultKind::Texture:
			Value = MIR::FTextureDefault{Default.TextureFallback, Port->Type == EMaterialProgramValueType::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
			break;
		case EMaterialFunctionDefaultKind::Input:
			Value = FunctionInput(Default.InputId);
			break;
		case EMaterialFunctionDefaultKind::UV0:
		{
			const std::array Zero{0.f};
			const auto Channel = Literal(Zero);
			Value = Emit({.Instruction = MIR::EExternal::UVChannel,
				.ResultType = EMaterialProgramValueType::Float2, .Inputs = {Channel}});
			break;
		}
		case EMaterialFunctionDefaultKind::MaterialAttributes:
		{
			Value = Aggregate(InvalidIndex, [&](EMaterialProperty Property) -> std::optional<uint32> {
				return AttributeLiteral(Property, GetMaterialSurfaceOutputDefault(Default.Surface, Property));
			});
			break;
		}
		default: Fail("Function input has no usable binding or default."); break;
		}
		if (!MatchesType(Value, Port->Type)) Fail("Function default type does not match its input declaration.");
		if (const auto Index = Value.GetIndex(); Index
			&& !MatchesMaterialFunctionValueConstraint(
				GetNode(*Index).GetSemantics(), Port->Constraint))
			Fail("Function default does not satisfy its evaluation stage constraint.", PortId);
		PortStack.pop_back();
		if (!Result.Diagnostics.empty()) return MIR::InvalidIndex;
		BoundInputs.emplace(PortId, Value);
		return Value;
	}

	auto MIR::FGraphBuilderImpl::FunctionOutput(FGuid PortId, const FMaterialExpressionInput& Source)
		-> MIR::FValue
	{
		if (!Signature) return Fail("Function output terminal has no owning invocation.");
		const auto Port = std::ranges::find(Signature->Outputs, PortId, &FMaterialFunctionPort::Id);
		if (Port == Signature->Outputs.end()) return Fail("Function output terminal has no matching declaration.");
		const auto Value = TryValidCast(Resolve(Source), Port->Type);
		if (!MatchesType(Value, Port->Type)) return Fail("Function output source does not match its declared type.");
		if (const auto Index = Value.GetIndex(); Index
			&& !MatchesMaterialFunctionValueConstraint(
				GetNode(*Index).GetSemantics(), Port->Constraint))
			return Fail("Function output does not satisfy its evaluation stage constraint.", PortId);
		return Value;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto MIR::FGraphBuilderImpl::BindFunctionCall(const DMaterialExpressionFunctionCall& Call,
		FEmitter& Emitter, FGraphBuilderImpl* Child) -> void
	{
		if (Call.FunctionInputs.size() > MaterialFunctionMaxInputs || Call.FunctionOutputs.empty() || Call.FunctionOutputs.size() > MaterialFunctionMaxOutputs)
			return Emitter.Fail("Function call port bindings exceed their bounds.");
		using FPorts = std::span<const FMaterialFunctionPort>;
		const bool RequireBindings = Child || ValidationMode == EMaterialFunctionValidationMode::Compilation;
		const auto Inputs = Child ? FPorts(Child->Signature->Inputs) : RequireBindings ? Call.GetInputPorts() : FPorts{};
		const auto Outputs = Child ? FPorts(Child->Signature->Outputs) : Call.GetOutputPorts();
		std::set<FGuid> Ids;
		for (const auto& Binding : Call.FunctionInputs)
		{
			const auto Type = Binding.ExpectedType;
			if (!Binding.InputId.IsValid() || !Ids.insert(Binding.InputId).second || Type > EMaterialProgramValueType::MaterialAttributes)
				return Emitter.Fail("Function call input requires a unique valid typed port.", Binding.InputId);
			const auto& Default = Binding.InputDefault;
			if (!Default.empty() && (Default.size() > 4 || static_cast<EMaterialProgramValueType>(Default.size() - 1) != Type
				|| !std::ranges::all_of(Default, [](float Value) { return std::isfinite(Value); })))
				return Emitter.Fail("Retained function binding default has an invalid type or component.", Binding.InputId);
			if (!Binding.Input.IsConnected() && Binding.Input.OutputIndex != 0)
				return Emitter.Fail("Disconnected function binding has an output selector.", Binding.InputId);
			const auto Port = std::ranges::find(Inputs, Binding.InputId, &FMaterialFunctionPort::Id);
			if (RequireBindings && (Port == Inputs.end() || Port->Type != Type))
				return Emitter.Fail("Function call input binding does not match a typed port.", Binding.InputId);
			if (!Binding.Input.IsConnected())
			{
				if (RequireBindings && Port->bRequired && Default.empty())
					return Emitter.Fail("Required function input has no binding.", Binding.InputId);
				if (!Child || Default.empty()) continue;
			}
			PortStack.push_back(Binding.InputId);
			const auto Value = Binding.Input.IsConnected()
				? TryValidCast(Resolve(Binding.Input), Type) : MIR::FValue(Literal(Default));
			PortStack.pop_back();
			if (!MatchesType(Value, Type)) return Emitter.Fail("Function binding value does not match its declared type.", Binding.InputId);
			if (const auto Index = Value.GetIndex(); Child && Index
				&& !MatchesMaterialFunctionValueConstraint(GetNode(*Index).GetSemantics(), Port->Constraint))
				return Emitter.Fail("Function binding does not satisfy its evaluation stage constraint.", Binding.InputId);
			if (Child) Child->BoundInputs.emplace(Binding.InputId, Value);
		}
		for (const auto& Input : Inputs)
			if (Input.bRequired && !Ids.contains(Input.Id))
				return Emitter.Fail("Required function input has no binding.", Input.Id);
		for (size_t Index = 0; Index < Call.FunctionOutputs.size(); ++Index)
		{
			const auto& Output = Call.FunctionOutputs[Index];
			if (!Output.OutputId.IsValid() || !Ids.insert(Output.OutputId).second || Output.ExpectedType > EMaterialProgramValueType::MaterialAttributes)
				return Emitter.Fail("Function call output requires a unique valid typed port.", Output.OutputId);
			const auto Port = std::ranges::find(Outputs, Output.OutputId, &FMaterialFunctionPort::Id);
			if (RequireBindings && (Port == Outputs.end() || Port->Type != Output.ExpectedType))
				return Emitter.Fail("Function call output binding does not match a typed port.", Output.OutputId);
			if (!Child)
				Emitter.Output(static_cast<int32>(Index), ValidationInput(Output.ExpectedType,
					Port == Outputs.end() ? EMaterialEvaluationStage::Both : Port->Constraint.Stages));
		}
	}
#endif

	auto MIR::FGraphBuilderImpl::FunctionCall(const DMaterialExpressionFunctionCall& Call, MIR::FEmitter& Emitter) -> void
	{
#if !DURIN_WITH_EDITORONLY_DATA
		return Emitter.Fail("Function call has no available expression body.");
#else
		if (!Result.Diagnostics.empty()) return;
		if (ValidationMode)
		{
			if (ValidationMode == EMaterialFunctionValidationMode::Compilation && !IsValid(Call.Function.Get()))
				return Emitter.Fail("Function dependency is missing.");
			if (!Call.Function && Call.FunctionInputs.empty() && Call.FunctionOutputs.empty()) return;
			return BindFunctionCall(Call, Emitter, nullptr);
		}
		const auto* Function = Cast<DMaterialFunction>(Call.Function.Get());
		if (!IsValid(Function)) return Emitter.Fail("Function call has no available expression body.");
		if (Shared->ActiveFunctions.size() >= MaterialFunctionMaxCallDepth
			|| std::ranges::contains(Shared->ActiveFunctions, Function))
			return Emitter.Fail("Function Build contains recursion or exceeds the call depth bound.");
		auto Found = Shared->Functions.find(Function);
		if (Found == Shared->Functions.end())
		{
			if (Shared->Functions.size() >= MaterialFunctionMaxDependencies) return Emitter.Fail("Function Build exceeds the dependency bound.");
			auto Body = Function->GetExpressionBody();
			if (Body.AssetPath.size() > MaterialProgramMaxStringBytes)
				return Emitter.Fail("Function asset path exceeds the string bound.");
			auto Validation = ValidateMaterialFunctionSignature(Body.Signature);
			if (!Validation)
			{
				Result.Diagnostics = std::move(Validation.Diagnostics);
				for (auto& Diagnostic : Result.Diagnostics)
				{
					Diagnostic.FunctionAssetPath = Body.AssetPath;
					Diagnostic.CallPath = CallPath;
					Diagnostic.CallPath.push_back(Call.Id);
				}
				return;
			}
			Found = Shared->Functions.emplace(Function, std::move(Body)).first;
		}
		const auto& Body = Found->second;
		MIR::FGraphBuilderImpl Child(*this, Body, Call.Id);
		if (!Result.Diagnostics.empty()) return;
		BindFunctionCall(Call, Emitter, &Child);
		if (!Result.Diagnostics.empty()) return;
		std::set<FGuid> TerminalIds;
		std::map<FGuid, DMaterialExpression*> OutputTerminals;
		for (auto* Expression : Child.Expressions)
		{
			const auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression);
			const auto* Output = Cast<DMaterialExpressionFunctionOutput>(Expression);
			if (!Input && !Output) continue;
			const auto PortId = Input ? Input->Port.Id : Output->Port.Id;
			const auto& Ports = Input ? Body.Signature.Inputs : Body.Signature.Outputs;
			if (!std::ranges::contains(Ports, PortId, &FMaterialFunctionPort::Id) || !TerminalIds.insert(PortId).second)
				{ Child.Fail("Function terminal does not match a unique declared port."); return; }
			if (Output) OutputTerminals.emplace(PortId, Expression);
		}
		for (const auto& Output : Body.Signature.Outputs)
			if (!OutputTerminals.contains(Output.Id)) { Child.Fail("Function output has no terminal expression."); return; }
		Shared->ActiveFunctions.push_back(Function);
		// Each invocation owns an independent node/output cache.
		if (!bCompileReachableOnly) Child.BuildAllExpressions();
		for (size_t Index = 0; Index < Call.FunctionOutputs.size(); ++Index)
			Emitter.Output(static_cast<int32>(Index), Child.Resolve({OutputTerminals.at(Call.FunctionOutputs[Index].OutputId)}));
		Shared->ActiveFunctions.pop_back();
		if (!Result.Diagnostics.empty()) return;
#endif
	}
}
