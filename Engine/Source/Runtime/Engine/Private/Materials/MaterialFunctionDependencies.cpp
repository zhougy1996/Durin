#if DURIN_WITH_EDITOR
#include "Materials/MaterialFunctionValidation.h"
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialExpressionParameter.h"
#include "DObject/ObjectGraphReplacement.h"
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

	namespace
	{
		auto RefreshCall(DMaterialExpressionFunctionCall& Call, DMaterialFunctionInterface* Function,
			const FMaterialFunctionSignature* PreviousSignature) -> bool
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
					Binding.Input = Old->Input;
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

	auto DMaterialExpressionFunctionCall::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		const auto Ports = GetInputPorts();
		if (Index < 0 || static_cast<size_t>(Index) >= Ports.size()) return {};
		const auto& Port = Ports[Index];
		return {.Name = Port.Name, .Type = Port.Type, .bAllowImplicitCast = true, .StoredIndex = FindInputBindingIndex(Port.Id), .FunctionPort = &Port};
	}

	auto DMaterialExpressionFunctionCall::GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput>
	{
		const auto Ports = GetOutputPorts();
		if (Index < 0 || static_cast<size_t>(Index) >= Ports.size()) return {};
		const auto& Port = Ports[Index];
		return FMaterialExpressionOutput{.Name = Port.Name, .Type = Port.Type, .StoredIndex = FindOutputBindingIndex(Port.Id),
			.PortId = Port.Id, .FunctionPort = &Port};
	}

	auto DMaterialExpressionFunctionCall::RefreshFunctionBindings() -> bool
	{
		return RefreshCall(*this, Function.Get(), nullptr);
	}

	auto DMaterialExpressionFunctionCall::SetMaterialFunction(DMaterialFunctionInterface* NewFunction) -> bool
	{
		auto* Owner = GetOuter();
		const bool bGraphOwner = Cast<DMaterialFunction>(Owner) || Cast<DMaterial>(Owner);
		if (NewFunction && bGraphOwner)
		{
			const auto* Material = Cast<DMaterial>(Owner);
			const auto& Collection = Material ? Material->GetExpressionCollection() : Cast<DMaterialFunction>(Owner)->GetExpressionCollection();
			if (!Private::CollectParameterDefinitions(*Owner, Collection, {.ChangedCall = this, .NewFunction = NewFunction}))
				return false;
		}
		const auto* Previous = Function && NewFunction != Function.Get() ? &Function->GetFunctionSignature() : nullptr;
		if (RefreshCall(*this, NewFunction, Previous) && bGraphOwner
			&& std::ranges::any_of(FMaterialExpressionEditing::GetExpressions(*Owner),
				[this](const auto& Expression) { return Expression.Get() == this; }))
			FMaterialExpressionEditing::Publish(*Owner);
		return NewFunction != nullptr;
	}

	auto Private::ReferencesFunction(const DMaterial& Root, const std::function<bool(DMaterialFunctionInterface*)>& Matches) -> bool
	{
		std::unordered_set<DMaterialFunctionInterface*> Visited;
		const auto Depends = [&](auto&& Self, DMaterialFunctionInterface* Candidate) -> bool {
			if (!IsValid(Candidate) || !Visited.emplace(Candidate).second) return false;
			// Malformed excessive closures must still fail/recover when edited.
			if (Matches(Candidate) || Visited.size() > MaterialFunctionMaxDependencies) return true;
			for (const auto& Dependency : Candidate->GetFunctionDependencies())
				if (Self(Self, Dependency.Get())) return true;
			return false;
		};
		if (Depends(Depends, Root.GetFunctionPreviewSource())) return true;
		for (const auto& Expression : Root.GetExpressionCollection().Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get());
				Call && Depends(Depends, Call->Function.Get())) return true;
		return false;
	}

	namespace
	{
		struct FParameterProjection
		{
			struct FDeclaration
			{
				const DObject* Owner;
				FGuid Node;
			};

			std::vector<FMaterialParameterDefinition> Definitions;
			std::vector<FDeclaration> Sources;
			std::unordered_map<FGuid, FMaterialParameterKey> DeclarationKeys;
			const FObjectReplacementMap* Replacements = nullptr;

			auto AddOwner(const DObject& Owner, const FMaterialExpressionCollection& Collection,
				const FMaterialParameterDefinition* Shared = nullptr) -> FMaterialProgramValidationResult;
			auto VisitDependencies(std::span<DMaterialFunctionInterface* const> Roots, std::string_view OwnerPath, bool bRequireBindings)
				-> FMaterialProgramValidationResult;
		};
	}

	auto FParameterProjection::AddOwner(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		const FMaterialParameterDefinition* Shared) -> FMaterialProgramValidationResult
	{
		const auto Fail = [&](FGuid Node, std::string Message) -> FMaterialProgramValidationResult {
			return {.Diagnostics = {{.NodeId = Node, .Message = std::move(Message), .FunctionAssetPath = Owner.GetObjectPath()}}};
		};
		std::unordered_set<FGuid> NodeIds;
		std::unordered_map<FMaterialParameterKey, FMaterialParameterDefinition, FMaterialParameterKey::FHash> Local;
		for (const auto& Expression : Collection.Expressions)
			if (!IsValid(Expression.Get()) || !Expression->Id.IsValid() || !NodeIds.insert(Expression->Id).second)
				return Fail({}, "Material expression identity is missing or duplicated.");
		for (const auto& Expression : Collection.Expressions)
		{
			const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get());
			if (!Parameter) continue;
			auto Definition = Parameter->GetParameterDefinition();
			if (Shared && Definition.Id == Shared->Id)
			{
				if (Definition.Type != Shared->Type) return Fail(Expression->Id, "Shared parameter types disagree.");
				Definition = *Shared;
			}
			if (!Definition.Id.IsValid() || NodeIds.contains(Definition.Id))
				return Fail(Expression->Id, "Parameter identity must be valid and distinct from node identity.");
			// A later owner can be hidden by an earlier declaration. Validate it before merging.
			const auto [Identity, NewId] = DeclarationKeys.try_emplace(Definition.Id, Definition.GetKey());
			if (!NewId && Identity->second != Definition.GetKey())
				return Fail(Expression->Id, std::format("Parameter GUID {} has conflicting declarations '{}' and '{}'.",
					Definition.Id.ToString(), Identity->second.Name.ToString(), Definition.Name.ToString()));
			const auto [Peer, FirstLocal] = Local.try_emplace(Definition.GetKey(), Definition);
			if (!FirstLocal)
			{
				if (Peer->second != Definition)
					return Fail(Expression->Id, std::format("Conflicting local declarations for '{}'.", Definition.Name.ToString()));
				continue;
			}
			const auto Existing = std::ranges::find(Definitions, Definition.GetKey(), &FMaterialParameterDefinition::GetKey);
			if (Existing != Definitions.end())
			{
				const auto& Source = Sources[Existing - Definitions.begin()];
				if (!Existing->Value.HasSameType(Definition.Value))
					return Fail(Expression->Id, std::format("Parameter type or dimension conflict for '{}': {} [{}] and {} [{}].",
						Definition.Name.ToString(), Source.Owner->GetObjectPath(), Source.Node.ToString(),
						Owner.GetObjectPath(), Expression->Id.ToString()));
				if (auto Valid = ValidateMaterialParameterDefinitions(std::span(&Definition, 1)); !Valid)
					return Fail(Expression->Id, std::string(GetMaterialParameterErrorText(Valid.Error)));
				if (Existing->Value != Definition.Value)
					DURIN_WARN("Parameter '{}' uses the default from '{}' instead of the differing default in '{}'.",
						Definition.Name.ToString(), Source.Owner->GetObjectPath(), Owner.GetObjectPath());
				continue;
			}
			if (Definitions.size() >= MaterialMaxParameterDefinitionCount)
				return Fail(Expression->Id, std::string(GetMaterialParameterErrorText(EMaterialParameterError::TooManyDefinitions)));
			Definitions.push_back(std::move(Definition));
			Sources.push_back({&Owner, Expression->Id});
		}
		if (Cast<DMaterialFunction>(&Owner)) return Private::ValidateFunctionPorts(Collection);
		return {.bSucceeded = true};
	}

	auto FParameterProjection::VisitDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		std::string_view OwnerPath, bool bRequireBindings) -> FMaterialProgramValidationResult
	{
		check(IsInGameThread());
		FMaterialProgramValidationResult Result;
		std::unordered_map<DMaterialFunctionInterface*, uint32> Heights;
		std::unordered_set<std::string> Paths;
		const auto Fail = [&](std::string Message, std::string Path) -> uint32 {
			Result.Diagnostics.push_back({.Message = std::move(Message),
				.FunctionAssetPath = std::move(Path)});
			return 0;
		};
		const auto Visit = [&](auto&& Self, DMaterialFunctionInterface* Function, uint32 Depth) -> uint32 {
			if (Replacements)
				if (const auto* Entry = Replacements->Find(Function))
					Function = Cast<DMaterialFunctionInterface>(Entry->Replacement);
			if (!IsValid(Function)) return Fail("Function dependency is missing.", {});
			const auto Path = Function->GetObjectPath();
			if (!OwnerPath.empty() && Path == OwnerPath) return Fail("Recursive function calls are not supported.", Path);
			// Zero marks a function on this path. Completed heights include the function itself.
			const auto [Entry, Inserted] = Heights.try_emplace(Function, 0);
			auto& Height = Entry->second;
			if (!Inserted && !Height) return Fail("Recursive function calls are not supported.", Path);
			if (Depth + std::max(Height, 1u) > MaterialFunctionMaxCallDepth)
				return Fail("Function call depth exceeds the closure bound.", Path);
			if (!Inserted) return Height;
			if (Paths.size() >= MaterialFunctionMaxDependencies || Path.size() > MaterialProgramMaxStringBytes)
				return Fail("Function dependency count or path exceeds the closure bound.", Path);
			if (!Paths.insert(Path).second) return Fail("Distinct function owners have the same asset path.", Path);
			const auto* Concrete = Cast<DMaterialFunction>(Function);
			if (!Concrete) return Fail("Function has no typed expression body.", Path);
			const auto Revision = Function->GetFunctionRevision();
			const auto& Expressions = Concrete->GetExpressionCollection().Expressions;
			for (const auto& Expression : Expressions)
				if (IsValid(Expression.Get()) && Expression->GetOuter() != Function)
					return Fail("Expression children cannot be shared between graph owners.", Path);
			auto Validation = AddOwner(*Function, Concrete->GetExpressionCollection());
			if (!Validation)
			{
				for (auto& Diagnostic : Validation.Diagnostics) Diagnostic.FunctionAssetPath = Path;
				Result = std::move(Validation);
				return 0;
			}
			uint32 ChildHeight = 0;
			for (const auto& Expression : Expressions)
				if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
				{
					auto* Dependency = Call->Function.Get();
					// Unbound calls have no declarations. A selected output still diagnoses them during compilation.
					if (!Dependency && !bRequireBindings) continue;
					if (!IsValid(Dependency)) return Fail("Function dependency is missing.", Path);
					const auto Nested = Self(Self, Dependency, Depth + 1);
					if (!Nested) return 0;
					ChildHeight = std::max(ChildHeight, Nested);
				}
			if (Function->GetFunctionRevision() != Revision || Function->GetObjectPath() != Path)
				return Fail("Function changed while its dependencies were validated.", Path);
			Height = ChildHeight + 1;
			return Height;
		};
		for (auto* Root : Roots) if (!Visit(Visit, Root, 0)) return Result;
		const auto Validation = ValidateMaterialParameterDefinitions(Definitions);
		if (!Validation)
		{
			const auto It = std::ranges::find(Definitions, Validation.ParameterId, &FMaterialParameterDefinition::Id);
			if (It == Definitions.end()) return {.Diagnostics = {{.Message = std::string(GetMaterialParameterErrorText(Validation.Error))}}};
			const auto& Source = Sources[It - Definitions.begin()];
			return {.Diagnostics = {{.NodeId = Source.Node,
				.Message = std::format("{} [parameter {}]", GetMaterialParameterErrorText(Validation.Error), Validation.ParameterId.ToString()),
				.FunctionAssetPath = Source.Owner->GetObjectPath()}}};
		}
		return {.bSucceeded = true};
	}

	auto ValidateMaterialFunctionDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		std::string_view OwnerPath) -> FMaterialProgramValidationResult
	{
		return FParameterProjection{}.VisitDependencies(Roots, OwnerPath, true);
	}

	auto Private::CollectParameterDefinitions(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		FParameterProjectionOptions Options)
		-> std::expected<std::vector<FMaterialParameterDefinition>, FMaterialProgramDiagnostic>
	{
		FParameterProjection Projection{.Replacements = Options.Replacements};
		if (auto Local = Projection.AddOwner(Owner, Collection, Options.SharedParameter); !Local)
			return std::unexpected(std::move(Local.Diagnostics.front()));
		std::vector<DMaterialFunctionInterface*> Roots;
		const auto* Material = Cast<DMaterial>(&Owner);
		if (Options.Preview) Roots.push_back(Options.Preview);
		else if (Material && Material->GetFunctionPreviewOutput().IsValid()) Roots.push_back(Material->GetFunctionPreviewSource());
		for (const auto& Expression : Collection.Expressions)
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
			{
				auto* Function = Call == Options.ChangedCall ? Options.NewFunction : Call->Function.Get();
				if (Function) Roots.push_back(Function);
			}
		if (auto Result = Projection.VisitDependencies(Roots, Owner.GetObjectPath(), false); !Result)
			return std::unexpected(std::move(Result.Diagnostics.front()));
		if (Options.SourcePaths)
			for (size_t Index = 0; Index < Projection.Definitions.size(); ++Index)
				Options.SourcePaths->emplace(Projection.Definitions[Index].Id, Projection.Sources[Index].Owner->GetObjectPath());
		std::ranges::sort(Projection.Definitions, {}, &FMaterialParameterDefinition::Id);
		return std::move(Projection.Definitions);
	}
}
#endif
