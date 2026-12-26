#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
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

	auto MIR::FEmitter::FunctionValue(FValue Value, const FMaterialFunctionPort& Port) -> FValue
	{
		const auto Type = Port.Type;
		if (!Builder.Result.Diagnostics.empty()) return InvalidIndex;
		if (const auto Index = Value.GetIndex(); Index != InvalidIndex)
		{
			const auto Result = ValidCast(Index, Type);
			if (Result != InvalidIndex && !MatchesMaterialFunctionValueConstraint(GetNode(Result).GetSemantics(), Port.Constraint))
				return Builder.Fail("Function port value has an incompatible evaluation stage.");
			return Result;
		}
		if (const auto* Texture = Value.GetTextureDefault(); Texture && Texture->Type == Type) return Value;
		if (Value.GetAttributes() && Type == EMaterialProgramValueType::MaterialAttributes) return Value;
		return Builder.Fail("Function port value has an incompatible type.");
	}

	auto MIR::FEmitter::FunctionInput(const FMaterialFunctionPort& Port) -> MIR::FValue
	{
		if (!Builder.bFunction) return Builder.Fail("Function input terminal has no owning invocation.");
		const auto [Entry, Inserted] = Builder.BoundInputs.try_emplace(Port.Id);
		auto& Value = Entry->second;
		if (!Inserted) return Value;
		const TGuardValue InputPort(Builder.DiagnosticPort, Port.Id);
		if (Port.bRequired)
		{
			if (!Builder.bFunctionPreview) return Builder.Fail("Required function input has no binding.");
			Value = Builder.FunctionPreviewInput(Port.Type);
			return Value;
		}
		const auto& Default = Port.Default;
		switch (Default.Kind)
		{
		case EMaterialFunctionDefaultKind::Numeric:
		{
			const std::array Components{Default.Numeric.X, Default.Numeric.Y, Default.Numeric.Z, Default.Numeric.W};
			if (Port.Type > EMaterialProgramValueType::Float4) return Builder.Fail("Numeric function default has a non-numeric type.");
			Value = Literal(std::span(Components).first(static_cast<size_t>(Port.Type) + 1));
			break;
		}
		case EMaterialFunctionDefaultKind::Texture:
			Value = MIR::FTextureDefault{Default.TextureFallback, Port.Type};
			break;
#if DURIN_WITH_EDITORONLY_DATA
		case EMaterialFunctionDefaultKind::Input:
		{
			const auto* Referenced = Builder.Shared->ActiveFunctions.back()->FindInputPort(Default.InputId);
			if (!Referenced) return Builder.Fail("Function default refers to a missing input.");
			Value = FunctionInput(*Referenced);
			break;
		}
#endif
		case EMaterialFunctionDefaultKind::UV0:
			Value = UVChannel(0);
			break;
		case EMaterialFunctionDefaultKind::MaterialAttributes:
			Value = AttributeDefaults(Default.Surface);
			break;
		default: return Builder.Fail("Function input has no usable binding or default.");
		}
		return FunctionValue(Value, Port);
	}

	auto MIR::FEmitter::FunctionOutput(const DMaterialExpressionFunctionOutput& Terminal) -> void
	{
		if (!Builder.bFunction) return Fail("Function output terminal has no owning invocation.");
		const auto& Port = Terminal.Port;
		const auto Source = Resolve(Terminal.Source);
		const TGuardValue OutputPort(Builder.DiagnosticPort, Port.Id);
		Output(0, FunctionValue(Source, Port));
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
#endif

	auto MIR::FGraphBuilderImpl::FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void
	{
#if !DURIN_WITH_EDITORONLY_DATA
		return Emitter.Fail("Function call has no available expression body.");
#else
		if (!Result.Diagnostics.empty()) return;
		const auto* Function = IsValid(Call.Function.Get()) ? Cast<DMaterialFunction>(Call.Function.Get()) : nullptr;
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
		if (Call.FunctionInputs.size() > MaterialFunctionMaxInputs || Call.FunctionOutputs.empty() || Call.FunctionOutputs.size() > MaterialFunctionMaxOutputs)
			return Emitter.Fail("Function call port bindings exceed their bounds.");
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
			const auto* Port = Function->FindInputPort(Binding.InputId);
			if (!Port || Port->Type != Type)
				return Emitter.Fail("Function call input binding does not match a typed port.");
			if (!Binding.Input.IsConnected())
			{
				if (Port->bRequired && Default.empty())
					return Emitter.Fail("Required function input has no binding.");
				if (Default.empty()) continue;
			}
			const auto Source = Binding.Input.IsConnected() ? Resolve(Binding.Input) : MIR::FValue(Emitter.Literal(Default));
			const auto Value = Emitter.FunctionValue(Source, *Port);
			if (!Result.Diagnostics.empty()) return;
			Child.BoundInputs.emplace(Binding.InputId, Value);
		}
		for (const auto& Input : Function->GetFunctionSignature().Inputs)
			if (Input.bRequired && !Ids.contains(Input.Id))
				return Emitter.Fail("Required function input has no binding.", Input.Id);
		// Resolve caller inputs before entering the callee so chained calls are not recursive.
		Shared->ActiveFunctions.push_back(Function);
		for (size_t Index = 0; Index < Call.FunctionOutputs.size() && Result.Diagnostics.empty(); ++Index)
		{
			const auto& Output = Call.FunctionOutputs[Index];
			if (!Output.OutputId.IsValid() || !Ids.insert(Output.OutputId).second || Output.ExpectedType > EMaterialProgramValueType::MaterialAttributes)
			{
				Emitter.Fail("Function call output requires a unique valid typed port.", Output.OutputId);
				break;
			}
			auto* Terminal = Function->FindOutputTerminal(Output.OutputId);
			if (!Terminal || Terminal->Port.Type != Output.ExpectedType)
			{
				Emitter.Fail("Function call output binding does not match a typed port.", Output.OutputId);
				break;
			}
			Emitter.Output(static_cast<int32>(Index), Child.Resolve({Terminal}));
		}
		Shared->ActiveFunctions.pop_back();
#endif
	}
}
