#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/Material.h"

namespace Durin
{
	auto DMaterialExpressionFunctionCall::VisitStoredInputs(const FStoredInputVisitor& Visit) -> void
	{
		for (uint32 Index = 0; Index < FunctionInputs.size(); ++Index)
			Visit(Index, FunctionInputs[Index].Input);
	}

#if DURIN_WITH_EDITORONLY_DATA
	namespace
	{
		auto RefreshCall(DMaterialExpressionFunctionCall& Call, DMaterialFunctionInterface* Function,
			const FMaterialFunctionSignature* PreviousSignature, bool bPublish) -> bool
		{
			FMaterialFunctionSignature Signature;
			if (Function) Signature = Function->GetFunctionSignature();
			for (auto* Ports : {&Signature.Inputs, &Signature.Outputs})
				std::ranges::stable_sort(*Ports, {}, &FMaterialFunctionPort::DisplayOrder);

			// A replacement function has independent IDs. Only that operation matches names.
			const auto OldId = [](const FMaterialFunctionPort& Port, const std::vector<FMaterialFunctionPort>* Previous) {
				if (!Previous) return Port.Id;
				const auto It = std::ranges::find_if(*Previous, [&](const auto& Old) { return FName(Old.Name) == FName(Port.Name); });
				return It == Previous->end() ? FGuid{} : It->Id;
			};
			std::vector<FMaterialExpressionFunctionInputBinding> Inputs;
			for (const auto& Port : Signature.Inputs)
			{
				auto& Binding = Inputs.emplace_back();
				const auto Id = OldId(Port, PreviousSignature ? &PreviousSignature->Inputs : nullptr);
				const auto Old = std::ranges::find(Call.FunctionInputs, Id, &FMaterialExpressionFunctionInputBinding::InputId);
				if (Old != Call.FunctionInputs.end())
				{
					Binding.Input = Old->Input;
					if (Old->ExpectedType == Port.Type) Binding.InputDefault = Old->InputDefault;
				}
				Binding.InputId = Port.Id;
				Binding.ExpectedType = Port.Type;
			}
			std::vector<FMaterialFunctionOutputBinding> Outputs;
			std::vector<int32> NewIndices(Call.FunctionOutputs.size(), -1);
			for (const auto& Port : Signature.Outputs)
			{
				const auto Id = OldId(Port, PreviousSignature ? &PreviousSignature->Outputs : nullptr);
				const auto Old = std::ranges::find(Call.FunctionOutputs, Id, &FMaterialFunctionOutputBinding::OutputId);
				if (Old != Call.FunctionOutputs.end()) NewIndices[Old - Call.FunctionOutputs.begin()] = static_cast<int32>(Outputs.size());
				Outputs.push_back({Port.Id, Port.Type});
			}
			if (Call.Function.Get() == Function && Call.FunctionInputs == Inputs && Call.FunctionOutputs == Outputs) return false;
			if (auto* Owner = Call.GetOuter(); Cast<DMaterial>(Owner) || Cast<DMaterialFunction>(Owner))
			{
				const auto Remap = [&](FMaterialExpressionInput& Input) {
					if (Input.Expression.Get() != &Call) return;
					if (Input.OutputIndex < 0 || static_cast<size_t>(Input.OutputIndex) >= NewIndices.size()
						|| NewIndices[Input.OutputIndex] < 0) Input = {};
					else Input.OutputIndex = NewIndices[Input.OutputIndex];
				};
				for (const auto& Expression : FMaterialExpressionEditing::GetExpressions(*Owner)) VisitStoredMaterialInputs(*Expression, Remap);
				if (auto* Material = Cast<DMaterial>(Owner)) FMaterialExpressionEditing::VisitRootConnections(*Material, Remap);
			}
			Call.Function = Function;
			Call.FunctionInputs = std::move(Inputs);
			Call.FunctionOutputs = std::move(Outputs);
			auto* Owner = Call.GetOuter();
			if (bPublish && (Cast<DMaterial>(Owner) || Cast<DMaterialFunction>(Owner))
				&& std::ranges::any_of(FMaterialExpressionEditing::GetExpressions(*Owner),
					[&](const auto& Expression) { return Expression.Get() == &Call; }))
				FMaterialExpressionEditing::Publish(*Owner);
			return true;
		}
	}

	auto DMaterialExpressionFunctionCall::GetInputPorts() const -> std::span<const FMaterialFunctionPort>
	{
		if (!IsValid(Function.Get())) return {};
		return Function->GetFunctionSignature().Inputs;
	}

	auto DMaterialExpressionFunctionCall::GetOutputPorts() const -> std::span<const FMaterialFunctionPort>
	{
		if (!IsValid(Function.Get())) return {};
		return Function->GetFunctionSignature().Outputs;
	}

	auto DMaterialExpressionFunctionCall::FindInputBindingIndex(FGuid PortId) const -> int32
	{
		const auto It = std::ranges::find(FunctionInputs, PortId, &FMaterialExpressionFunctionInputBinding::InputId);
		return It == FunctionInputs.end() ? -1 : static_cast<int32>(It - FunctionInputs.begin());
	}

	auto DMaterialExpressionFunctionCall::FindOutputBindingIndex(FGuid PortId) const -> int32
	{
		const auto It = std::ranges::find(FunctionOutputs, PortId, &FMaterialFunctionOutputBinding::OutputId);
		return It == FunctionOutputs.end() ? -1 : static_cast<int32>(It - FunctionOutputs.begin());
	}

	auto DMaterialExpressionFunctionCall::GetInput(int32 Index) -> FMaterialExpressionInput*
	{
		const auto Binding = GetInputInfo(Index).StoredIndex.value_or(-1);
		return Binding < 0 ? nullptr : &FunctionInputs[Binding].Input;
	}

	auto DMaterialExpressionFunctionCall::FindInputInfo(FGuid PortId) const -> FMaterialExpressionInputInfo
	{
		const auto Ports = GetInputPorts();
		const auto Port = std::ranges::find(Ports, PortId, &FMaterialFunctionPort::Id);
		return Port == Ports.end() ? FMaterialExpressionInputInfo{} : GetInputInfo(static_cast<int32>(Port - Ports.begin()));
	}
#endif

	auto DMaterialExpressionFunctionCall::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto Ports = GetInputPorts();
		if (Index < 0 || static_cast<size_t>(Index) >= Ports.size()) return {};
		const auto& Port = Ports[Index];
		const auto Binding = FindInputBindingIndex(Port.Id);
		return {.Name = Port.Name, .Type = Port.Type, .bAllowImplicitCast = true, .StoredIndex = Binding, .FunctionPort = &Port,
			.InlineDefault = Binding < 0 ? std::span<const float>{} : std::span<const float>(FunctionInputs[Binding].InputDefault)};
#else
		return {};
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterialExpressionFunctionCall::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		const auto Ports = GetOutputPorts();
		if (Index < 0 || static_cast<size_t>(Index) >= Ports.size()) return {};
		const auto& Port = Ports[Index];
		return FMaterialExpressionOutput{.Name = Port.Name, .Type = Port.Type, .StoredIndex = FindOutputBindingIndex(Port.Id),
			.PortId = Port.Id, .FunctionPort = &Port};
	}

	auto DMaterialExpressionFunctionCall::UpdateFromFunctionResource(bool bRecreateAndLinkNode) -> bool
	{
		return RefreshCall(*this, Function.Get(), nullptr, bRecreateAndLinkNode);
	}

	auto DMaterialExpressionFunctionCall::SetMaterialFunction(DMaterialFunctionInterface* NewFunction) -> bool
	{
		if (NewFunction && (Cast<DMaterialFunction>(GetOuter()) || Cast<DMaterial>(GetOuter())))
		{
			const std::array<DMaterialFunctionInterface*, 1> Roots{NewFunction};
			if (!ValidateMaterialFunctionDependencies(Roots, EMaterialFunctionValidationMode::Editing, GetOuter()->GetObjectPath()))
				return false;
		}
		const auto* Previous = Function && NewFunction != Function.Get() ? &Function->GetFunctionSignature() : nullptr;
		RefreshCall(*this, NewFunction, Previous, true);
		return NewFunction != nullptr;
	}
#endif

	auto ValidateMaterialFunctionDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		EMaterialFunctionValidationMode Mode, std::string_view OwnerPath) -> FMaterialProgramValidationResult
	{
#if !DURIN_WITH_EDITORONLY_DATA
		return {.Diagnostics = {{.Message = "Function has no typed expression body."}}};
#else
		check(IsInGameThread());
		FMaterialProgramValidationResult Result;
		std::unordered_map<DMaterialFunctionInterface*, uint32> Heights;
		std::unordered_set<std::string> Paths;
		std::vector<FGuid> CallPath;
		const auto Fail = [&](std::string Message, std::string Path) -> uint32 {
			Result.Diagnostics.push_back({.Message = std::move(Message),
				.FunctionAssetPath = std::move(Path), .CallPath = CallPath});
			return 0;
		};
		const auto Visit = [&](auto&& Self, DMaterialFunctionInterface* Function) -> uint32 {
			if (!IsValid(Function)) return Fail("Function dependency is missing.", {});
			const auto Path = Function->GetObjectPath();
			if (!OwnerPath.empty() && Path == OwnerPath) return Fail("Recursive function calls are not supported.", Path);
			// Zero marks a function on this path. Completed heights include the function itself.
			const auto [Entry, Inserted] = Heights.try_emplace(Function, 0);
			auto& Height = Entry->second;
			if (!Inserted && !Height) return Fail("Recursive function calls are not supported.", Path);
			if (CallPath.size() + std::max(Height, 1u) > MaterialFunctionMaxCallDepth)
				return Fail("Function call depth exceeds the closure bound.", Path);
			if (!Inserted) return Height;
			if (Paths.size() >= MaterialFunctionMaxDependencies || Path.size() > MaterialProgramMaxStringBytes)
				return Fail("Function dependency count or path exceeds the closure bound.", Path);
			if (!Paths.insert(Path).second) return Fail("Distinct function owners have the same asset path.", Path);
			const auto* Concrete = Cast<DMaterialFunction>(Function);
			if (!Concrete) return Fail("Function has no typed expression body.", Path);
			const auto Revision = Function->GetFunctionRevision();
			const auto& Expressions = Concrete->GetExpressionCollection().Expressions;
			auto Validation = Mode == EMaterialFunctionValidationMode::Editing
				? FMaterialExpressionEditing::ValidateStorage(*Function)
				: MIR::FGraphBuilderImpl(Concrete->GetExpressionCollection()).ValidateFunction(Concrete->GetFunctionSignature(), Mode);
			if (!Validation)
			{
				for (auto& Diagnostic : Validation.Diagnostics)
				{
					Diagnostic.FunctionAssetPath = Path;
					Diagnostic.CallPath = CallPath;
				}
				Result = std::move(Validation);
				return 0;
			}
			uint32 ChildHeight = 0;
			for (const auto& Expression : Expressions)
				if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
				{
					auto* Dependency = Call->Function.Get();
					if (!IsValid(Dependency)) return Fail("Function dependency is missing.", Path);
					CallPath.push_back(Call->Id);
					const auto Nested = Self(Self, Dependency);
					if (!Nested) return 0;
					CallPath.pop_back();
					ChildHeight = std::max(ChildHeight, Nested);
				}
			if (Function->GetFunctionRevision() != Revision || Function->GetObjectPath() != Path)
				return Fail("Function changed while its dependencies were validated.", Path);
			Height = ChildHeight + 1;
			return Height;
		};
		if (Roots.size() > MaterialProgramMaxNodeCount)
			return {.Diagnostics = {{.Message = "Function root count exceeds the authored node bound."}}};
		for (auto* Root : Roots) if (!Visit(Visit, Root)) return Result;
		Result.bSucceeded = true;
		return Result;
#endif
	}
}
