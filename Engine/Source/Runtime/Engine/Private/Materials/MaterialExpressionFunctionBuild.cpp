#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialFunction.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto DMaterialExpressionFunctionInput::Build(MIR::FEmitter& Emitter) const -> void
	{
		return Emitter.Output(0, Emitter.FunctionInput(Port));
	}

	auto DMaterialExpressionFunctionOutput::Build(MIR::FEmitter& Emitter) const -> void
	{
		Emitter.FunctionOutput(*this);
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

	auto MIR::FGraphBuilderImpl::ValidateFunction(const FMaterialFunctionSignature& Declared,
		EMaterialFunctionValidationMode Mode) -> FMaterialProgramValidationResult
	{
		auto Validation = ValidateMaterialFunctionSignature(Declared);
		if (!Validation) return Validation;
		ValidationMode = Mode;
		bFunction = true;
		for (DMaterialExpression* Expression : Expressions)
			if (Cast<DMaterialExpressionParameter>(Expression))
				Fail("Functions cannot declare material parameters.");
		BuildAllExpressions();
		auto Built = Finish({});
		return {.bSucceeded = static_cast<bool>(Built), .Diagnostics = std::move(Built.Diagnostics)};
	}

	auto MIR::FGraphBuilderImpl::FunctionInput(const FMaterialFunctionPort& Port) -> MIR::FValue
	{
		if (!bFunction) return Fail("Function input terminal has no owning invocation.");
		if (ValidationMode)
		{
			if ((Port.Type == EMaterialProgramValueType::Texture2D || Port.Type == EMaterialProgramValueType::TextureCube)
				&& Port.Default.Kind == EMaterialFunctionDefaultKind::Texture)
				return MIR::FTextureDefault{Port.Default.TextureFallback, Port.Type == EMaterialProgramValueType::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
			return ValidationInput(Port.Type, Port.Constraint.Stages);
		}
		const auto [Entry, Inserted] = BoundInputs.try_emplace(Port.Id);
		auto& Value = Entry->second;
		if (!Inserted) return Value;
		const TGuardValue InputPort(DiagnosticPort, Port.Id);
		if (Port.bRequired)
		{
			if (!bFunctionPreview) return Fail("Required function input has no binding.");
			Value = FunctionPreviewInput(Port.Type);
			return Value;
		}
		const auto& Default = Port.Default;
		switch (Default.Kind)
		{
		case EMaterialFunctionDefaultKind::Numeric:
		{
			const std::array Components{Default.Numeric.X, Default.Numeric.Y, Default.Numeric.Z, Default.Numeric.W};
			if (Port.Type > EMaterialProgramValueType::Float4) return Fail("Numeric function default has a non-numeric type.");
			Value = Literal(std::span(Components).first(static_cast<size_t>(Port.Type) + 1));
			break;
		}
		case EMaterialFunctionDefaultKind::Texture:
			Value = MIR::FTextureDefault{Default.TextureFallback, Port.Type == EMaterialProgramValueType::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
			break;
#if DURIN_WITH_EDITORONLY_DATA
		case EMaterialFunctionDefaultKind::Input:
		{
			const auto* Referenced = Shared->ActiveFunctions.back()->FindInputPort(Default.InputId);
			if (!Referenced) return Fail("Function default refers to a missing input.");
			Value = FunctionInput(*Referenced);
			break;
		}
#endif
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
		default: return Fail("Function input has no usable binding or default.");
		}
		if (!MatchesType(Value, Port.Type)) return Fail("Function default type does not match its input declaration.");
		if (const auto Index = Value.GetIndex(); Index
			&& !MatchesMaterialFunctionValueConstraint(GetNode(*Index).GetSemantics(), Port.Constraint))
			return Fail("Function default does not satisfy its evaluation stage constraint.");
		return Value;
	}

	auto MIR::FEmitter::FunctionOutput(const DMaterialExpressionFunctionOutput& Terminal) -> void
	{
		if (!Builder.bFunction) return Fail("Function output terminal has no owning invocation.");
		const auto& Port = Terminal.Port;
		const auto Value = Builder.TryValidCast(Resolve(Terminal.Source), Port.Type);
		if (!Builder.MatchesType(Value, Port.Type)) return Fail("Function output source does not match its declared type.", Port.Id);
		if (const auto Index = Value.GetIndex(); Index
			&& !MatchesMaterialFunctionValueConstraint(GetNode(*Index).GetSemantics(), Port.Constraint))
			return Fail("Function output does not satisfy its evaluation stage constraint.", Port.Id);
		Output(0, Value);
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto MIR::FGraphBuilderImpl::CheckFunctionSignature(const DMaterialFunction& Function) -> void
	{
		if (!Result.Diagnostics.empty()) return;
		auto Validation = ValidateMaterialFunctionSignature(Function.GetFunctionSignature());
		if (Validation) return;
		Result.Diagnostics = std::move(Validation.Diagnostics);
		for (auto& Diagnostic : Result.Diagnostics)
		{
			Diagnostic.FunctionAssetPath = FunctionPath;
			Diagnostic.CallPath = CallPath;
		}
	}

	auto MIR::FGraphBuilderImpl::BindFunctionCall(const DMaterialExpressionFunctionCall& Call,
		FEmitter& Emitter, const DMaterialFunction* Function, FGraphBuilderImpl* Child) -> void
	{
		if (Call.FunctionInputs.size() > MaterialFunctionMaxInputs || Call.FunctionOutputs.empty() || Call.FunctionOutputs.size() > MaterialFunctionMaxOutputs)
			return Emitter.Fail("Function call port bindings exceed their bounds.");
		const bool RequireBindings = Child || ValidationMode == EMaterialFunctionValidationMode::Compilation;
		const auto Inputs = RequireBindings ? Call.GetInputPorts() : std::span<const FMaterialFunctionPort>{};
		std::set<FGuid> Ids;
		for (const auto& Binding : Call.FunctionInputs)
		{
			const TGuardValue InputPort(DiagnosticPort, Binding.InputId);
			const auto Type = Binding.ExpectedType;
			if (!Binding.InputId.IsValid() || !Ids.insert(Binding.InputId).second || Type > EMaterialProgramValueType::MaterialAttributes)
				return Emitter.Fail("Function call input requires a unique valid typed port.");
			const auto& Default = Binding.InputDefault;
			if (!Default.empty() && (Default.size() > 4 || static_cast<EMaterialProgramValueType>(Default.size() - 1) != Type
				|| !std::ranges::all_of(Default, [](float Value) { return std::isfinite(Value); })))
				return Emitter.Fail("Retained function binding default has an invalid type or component.");
			if (!Binding.Input.IsConnected() && Binding.Input.OutputIndex != 0)
				return Emitter.Fail("Disconnected function binding has an output selector.");
			const auto* Port = RequireBindings ? Function->FindInputPort(Binding.InputId) : nullptr;
			if (RequireBindings && (!Port || Port->Type != Type))
				return Emitter.Fail("Function call input binding does not match a typed port.");
			if (!Binding.Input.IsConnected())
			{
				if (RequireBindings && Port->bRequired && Default.empty())
					return Emitter.Fail("Required function input has no binding.");
				if (!Child || Default.empty()) continue;
			}
			const auto Value = Binding.Input.IsConnected()
				? TryValidCast(Resolve(Binding.Input), Type) : MIR::FValue(Literal(Default));
			if (!MatchesType(Value, Type)) return Emitter.Fail("Function binding value does not match its declared type.");
			if (const auto Index = Value.GetIndex(); Child && Index
				&& !MatchesMaterialFunctionValueConstraint(GetNode(*Index).GetSemantics(), Port->Constraint))
				return Emitter.Fail("Function binding does not satisfy its evaluation stage constraint.");
			if (Child) Child->BoundInputs.emplace(Binding.InputId, Value);
		}
		for (const auto& Input : Inputs)
			if (Input.bRequired && !Ids.contains(Input.Id))
				return Emitter.Fail("Required function input has no binding.", Input.Id);
		// Resolve caller inputs before entering the callee so chained calls are not recursive.
		if (Child)
		{
			Shared->ActiveFunctions.push_back(Function);
			if (!bCompileReachableOnly) Child->BuildAllExpressions();
		}
		for (size_t Index = 0; Index < Call.FunctionOutputs.size() && Result.Diagnostics.empty(); ++Index)
		{
			const auto& Output = Call.FunctionOutputs[Index];
			if (!Output.OutputId.IsValid() || !Ids.insert(Output.OutputId).second || Output.ExpectedType > EMaterialProgramValueType::MaterialAttributes)
			{
				Emitter.Fail("Function call output requires a unique valid typed port.", Output.OutputId);
				break;
			}
			auto* Terminal = Function ? Function->FindOutputTerminal(Output.OutputId) : nullptr;
			if (RequireBindings && (!Terminal || Terminal->Port.Type != Output.ExpectedType))
			{
				Emitter.Fail("Function call output binding does not match a typed port.", Output.OutputId);
				break;
			}
			Emitter.Output(static_cast<int32>(Index), Child ? Child->Resolve({Terminal})
				: ValidationInput(Output.ExpectedType, Terminal ? Terminal->Port.Constraint.Stages : EMaterialEvaluationStage::Both));
		}
		if (Child) Shared->ActiveFunctions.pop_back();
	}
#endif

	auto MIR::FGraphBuilderImpl::FunctionCall(const DMaterialExpressionFunctionCall& Call, MIR::FEmitter& Emitter) -> void
	{
#if !DURIN_WITH_EDITORONLY_DATA
		return Emitter.Fail("Function call has no available expression body.");
#else
		if (!Result.Diagnostics.empty()) return;
		const auto* Function = IsValid(Call.Function.Get()) ? Cast<DMaterialFunction>(Call.Function.Get()) : nullptr;
		if (ValidationMode)
		{
			if (ValidationMode == EMaterialFunctionValidationMode::Compilation && !Function)
				return Emitter.Fail("Function dependency is missing.");
			if (!Call.Function && Call.FunctionInputs.empty() && Call.FunctionOutputs.empty()) return;
			return BindFunctionCall(Call, Emitter, Function, nullptr);
		}
		if (!Function) return Emitter.Fail("Function call has no available expression body.");
		if (Shared->ActiveFunctions.size() >= MaterialFunctionMaxCallDepth
			|| std::ranges::contains(Shared->ActiveFunctions, Function))
			return Emitter.Fail("Function Build contains recursion or exceeds the call depth bound.");
		const auto [Entry, Inserted] = Shared->Functions.try_emplace(Function);
		if (Inserted)
		{
			if (Shared->Functions.size() > MaterialFunctionMaxDependencies) return Emitter.Fail("Function Build exceeds the dependency bound.");
			auto& Owner = Entry->second.Owner;
			Owner = {FObjectKey(Function), Function->GetObjectPath(), Function->GetFunctionRevision()};
			if (Owner.AssetPath.size() > MaterialProgramMaxStringBytes)
				return Emitter.Fail("Function asset path exceeds the string bound.");
		}
		MIR::FGraphBuilderImpl Child(*this, *Function, Entry->second, Call.Id);
		if (Inserted) Child.CheckFunctionSignature(*Function);
		if (!Result.Diagnostics.empty()) return;
		BindFunctionCall(Call, Emitter, Function, &Child);
#endif
	}
}
