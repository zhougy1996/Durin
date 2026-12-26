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
		if (!Builder.Context->Function) return Builder.Fail("Function input terminal has no owning invocation.");
		const TGuardValue InputPort(Builder.Context->DiagnosticPort, Port.Id);
#if DURIN_WITH_EDITORONLY_DATA
		if (const auto* Call = Builder.Context->Call)
		{
			const auto Index = Call->FindInputBindingIndex(Port.Id);
			const auto* Binding = Index >= 0 ? &Call->FunctionInputs[Index] : nullptr;
			const bool Connected = Binding && Binding->Input.IsConnected();
			const bool HasDefault = Binding && !Binding->InputDefault.empty();
			FValue Source;
			{
				const TGuardValue Caller(Builder.Context, Builder.Context->Parent);
				if (Binding && Binding->ExpectedType != Port.Type)
					return Builder.Fail("Function call input binding does not match a typed port.", Port.Id);
				if (Connected) Source = Resolve(Binding->Input);
				else if (HasDefault)
				{
					if (Binding->InputDefault.size() != static_cast<size_t>(Port.Type) + 1)
						return Builder.Fail("Function binding default has an invalid width.", Port.Id);
				}
				else if (Port.bRequired) return Builder.Fail("Required function input has no binding.", Port.Id);
			}
			if (Connected) return FunctionValue(Source, Port);
			if (HasDefault) return FunctionValue(Literal(Binding->InputDefault), Port);
		}
#endif
		if (Port.bRequired) return Builder.FunctionPreviewInput(Port.Type);
		FValue Value;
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
			auto* Referenced = Builder.Context->Function->FindInputTerminal(Default.InputId);
			if (!Referenced) return Builder.Fail("Function default refers to a missing input.");
			Value = Resolve({Referenced});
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
		if (!Builder.Context->Function) return Fail("Function output terminal has no owning invocation.");
		const auto& Port = Terminal.Port;
		const auto Source = Resolve(Terminal.Source);
		const TGuardValue OutputPort(Builder.Context->DiagnosticPort, Port.Id);
		Output(0, FunctionValue(Source, Port));
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto MIR::FGraphBuilderImpl::CheckFunctionSignature(const FSubgraphContext& Scope) -> void
	{
		if (!Result.Diagnostics.empty()) return;
		auto Validation = ValidateMaterialFunctionSignature(Scope.Function->GetFunctionSignature());
		if (Validation) return;
		Result.Diagnostics = std::move(Validation.Diagnostics);
		for (auto& Diagnostic : Result.Diagnostics)
		{
			Diagnostic.FunctionAssetPath = Scope.FunctionPath;
			Diagnostic.CallPath = Scope.CallPath;
		}
	}

	auto MIR::FGraphBuilderImpl::ResolveFunctionOutput(FSubgraphContext& Child, int32 Index) -> FValue
	{
		if (Index < 0 || static_cast<size_t>(Index) >= Child.Call->FunctionOutputs.size())
			return Fail("Function call output index is not bound.");
		const auto& Output = Child.Call->FunctionOutputs[Index];
		auto* Terminal = Child.Function->FindOutputTerminal(Output.OutputId);
		if (!Terminal || Terminal->Port.Type != Output.ExpectedType)
			return Fail("Function call output binding does not match a typed port.", Output.OutputId);
		const TGuardValue Callee(Context, &Child);
		return Resolve({Terminal});
	}
#endif

	auto MIR::FEmitter::FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void
	{
#if !DURIN_WITH_EDITORONLY_DATA
		return Fail("Function call has no available expression body.");
#else
		const auto* Function = IsValid(Call.Function.Get()) ? Cast<DMaterialFunction>(Call.Function.Get()) : nullptr;
		if (!Function) return Fail("Function call has no available expression body.");
		uint32 Depth = 0;
		for (auto* Scope = Builder.Context; Scope && Scope->Function; Scope = Scope->Parent)
			if (Scope->Function == Function || ++Depth >= MaterialFunctionMaxCallDepth)
				return Fail("Function Build contains recursion or exceeds the call depth bound.");

		auto& Functions = Builder.Functions;
		const auto [Entry, Inserted] = Functions.try_emplace(Function);
		auto& Owner = Entry->second;
		if (Inserted)
		{
			if (Functions.size() > MaterialFunctionMaxDependencies) return Fail("Function Build exceeds the dependency bound.");
			Owner = {FObjectKey(Function), Function->GetObjectPath(), Function->GetFunctionRevision()};
			if (Owner.AssetPath.size() > MaterialProgramMaxStringBytes)
				return Fail("Function asset path exceeds the string bound.");
		}
		auto& Child = Builder.Subgraphs[{Builder.Context, &Call}];
		Child.Parent = Builder.Context;
		Child.Call = &Call;
		Child.Function = Function;
		Child.FunctionPath = Owner.AssetPath;
		Child.CallPath = Builder.Context->CallPath;
		Child.CallPath.push_back(Call.Id);
		if (Inserted) Builder.CheckFunctionSignature(Child);
#endif
	}
}
