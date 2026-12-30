#if DURIN_WITH_EDITOR
#include "Materials/MaterialFunctionValidation.h"
#include "MaterialExpressionOwnership.h"
#include "Serialization/MemoryArchive.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialParameterCollection.h"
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
			if (Private::BuildCachedExpressionData(*Owner, Collection, {.ChangedCall = this, .NewFunction = NewFunction})->Error)
				return false;
		}
		const auto* Previous = Function && NewFunction != Function.Get() ? &Function->GetFunctionSignature() : nullptr;
		if (RefreshCall(*this, NewFunction, Previous) && bGraphOwner
			&& std::ranges::any_of(FMaterialExpressionEditing::GetExpressions(*Owner),
				[this](const auto& Expression) { return Expression.Get() == this; }))
			FMaterialExpressionEditing::Publish(*Owner);
		return NewFunction != nullptr;
	}

	namespace
	{
		struct FCachedExpressionDataBuilder
		{
			struct FDeclaration
			{
				const DObject* Owner;
				FGuid Node;
			};

			FMaterialCachedExpressionData Data;
			std::set<FGuid> FunctionIds;
			std::set<std::tuple<FGuid, uint32, uint32, FGuid>> CollectionLayouts;
			std::unordered_set<DMaterialParameterCollection*> Collections;
			std::vector<FDeclaration> Sources;
			std::unordered_map<FGuid, FMaterialParameterKey> DeclarationKeys;
			const FObjectReplacementMap* Replacements = nullptr;
			bool bRequireBindings = false;

			auto AddOwner(const DObject& Owner, const FMaterialExpressionCollection& Collection,
				std::vector<DMaterialFunctionInterface*>& Calls, Private::FCachedExpressionDataOptions Options = {})
				-> FMaterialProgramValidationResult;
			auto VisitDependencies(std::span<DMaterialFunctionInterface* const> Roots, std::string_view OwnerPath)
				-> FMaterialProgramValidationResult;
		};
	}

	auto FCachedExpressionDataBuilder::AddOwner(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		std::vector<DMaterialFunctionInterface*>& Calls, Private::FCachedExpressionDataOptions Options)
		-> FMaterialProgramValidationResult
	{
		const auto Fail = [&](FGuid Node, std::string Message) -> FMaterialProgramValidationResult {
			return {.Diagnostics = {{.NodeId = Node, .Message = std::move(Message), .FunctionAssetPath = Owner.GetObjectPath()}}};
		};
		std::unordered_set<FGuid> NodeIds;
		auto& Definitions = Data.Parameters;
		const bool bMaterial = Cast<DMaterial>(&Owner) != nullptr;
		for (const auto& Expression : Collection.Expressions)
			if (!IsValid(Expression.Get()) || !Expression->Id.IsValid() || !NodeIds.insert(Expression->Id).second)
				return Fail({}, "Material expression identity is missing or duplicated.");
		for (size_t Index = 0; Index < Collection.Expressions.size(); ++Index)
		{
			const auto& Expression = Collection.Expressions[Index];
			if (!Expression->GetShaderFunctionSource().empty())
				Data.ShaderFunctions.emplace(Expression->GetShaderFunctionSource());
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
			{
				// An unbound call contributes no declarations. Emission diagnoses selected outputs.
				auto* Function = Call == Options.ChangedCall ? Options.NewFunction : Call->Function.Get();
				if (Function || bRequireBindings) Calls.push_back(Function);
				continue;
			}
			if (auto* Parameter = Cast<DMaterialExpressionCollectionParameter>(Expression.Get()))
			{
				auto* Asset = Parameter->Collection.Get();
				if (!Asset || !Collections.insert(Asset).second) continue;
				Data.Collections.push_back({FWeakObjectPtr(Asset), Asset->GetSchemaRevision(), Asset->GetDefaultsRevision(), Asset->GetObjectPath()});
				if (const auto Layout = Asset->BuildLayout())
					CollectionLayouts.emplace(Asset->GetCollectionId(), Layout->SchemaVersion,
						Layout->UniformLayout.Identity.Version, Layout->UniformLayout.Identity.Id);
				else CollectionLayouts.emplace(Asset->GetCollectionId(), 0, 0, FGuid{});
			}
			auto Parameter = Expression->GetParameterValue();
			if (!Parameter) continue;
			auto& Definition = *Parameter;
			if (const auto* Shared = Options.SharedParameter; Shared && Definition.Id == Shared->Id)
			{
				if (Definition.GetType() != Shared->GetType()) return Fail(Expression->Id, "Shared parameter types disagree.");
				Definition = *Shared;
			}
			if (!Definition.Id.IsValid() || NodeIds.contains(Definition.Id))
				return Fail(Expression->Id, "Parameter identity must be valid and distinct from node identity.");
			// A later owner can be hidden by an earlier declaration. Validate it before merging.
			const auto [Identity, NewId] = DeclarationKeys.try_emplace(Definition.Id, Definition.GetKey());
			if (!NewId && Identity->second != Definition.GetKey())
				return Fail(Expression->Id, std::format("Parameter GUID {} has conflicting declarations '{}' and '{}'.",
					Definition.Id.ToString(), Identity->second.Name.ToString(), Definition.Name.ToString()));
			const auto Existing = std::ranges::find(Definitions, Definition.GetKey(), &FMaterialParameterMetadata::GetKey);
			if (Existing != Definitions.end())
			{
				const auto Slot = Existing - Definitions.begin();
				if (bMaterial) Data.LocalExpressions[Slot].push_back(Index);
				const auto& Source = Sources[Slot];
				if (!Existing->Value.HasSameType(Definition.Value))
					return Fail(Expression->Id, std::format("Parameter type or dimension conflict for '{}': {} [{}] and {} [{}].",
						Definition.Name.ToString(), Source.Owner->GetObjectPath(), Source.Node.ToString(),
						Owner.GetObjectPath(), Expression->Id.ToString()));
				if (auto Valid = ValidateMaterialParameterDefinitions(std::span(&Definition, 1)); !Valid)
					return Fail(Expression->Id, std::string(GetMaterialParameterErrorText(Valid.Error)));
				if (Existing->Value != Definition.Value)
					DURIN_WARN("Parameter '{}' uses the default from '{}' [{}] instead of the differing default in '{}' [{}].",
						Definition.Name.ToString(), Source.Owner->GetObjectPath(), Source.Node.ToString(), Owner.GetObjectPath(), Expression->Id.ToString());
				continue;
			}
			auto& Local = Data.LocalExpressions.emplace_back();
			if (bMaterial) Local.push_back(Index);
			Definitions.push_back(std::move(Definition));
			Sources.push_back({&Owner, Expression->Id});
		}
		if (Cast<DMaterialFunction>(&Owner)) return Private::ValidateFunctionPorts(Collection);
		return {.bSucceeded = true};
	}

	auto FCachedExpressionDataBuilder::VisitDependencies(std::span<DMaterialFunctionInterface* const> Roots,
		std::string_view OwnerPath) -> FMaterialProgramValidationResult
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
			Data.Functions.push_back({FObjectKey(Function), Path, Concrete->GetStateId()});
			FunctionIds.insert(Concrete->GetStateId());
			const auto Revision = Function->GetFunctionRevision();
			const auto& Expressions = Concrete->GetExpressionCollection().Expressions;
			for (const auto& Expression : Expressions)
				if (IsValid(Expression.Get()) && Expression->GetOuter() != Function)
					return Fail("Expression children cannot be shared between graph owners.", Path);
			std::vector<DMaterialFunctionInterface*> Calls;
			auto Validation = AddOwner(*Function, Concrete->GetExpressionCollection(), Calls);
			if (!Validation)
			{
				for (auto& Diagnostic : Validation.Diagnostics) Diagnostic.FunctionAssetPath = Path;
				Result = std::move(Validation);
				return 0;
			}
			uint32 ChildHeight = 0;
			for (auto* Dependency : Calls)
			{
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
		const auto& Definitions = Data.Parameters;
		const auto Validation = ValidateMaterialParameterDefinitions(Definitions);
		if (!Validation)
		{
			const auto It = std::ranges::find(Definitions, Validation.ParameterId, &FMaterialParameterMetadata::Id);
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
		return FCachedExpressionDataBuilder{.bRequireBindings = true}.VisitDependencies(Roots, OwnerPath);
	}

	auto Private::BuildCachedExpressionData(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		FCachedExpressionDataOptions Options)
		-> std::shared_ptr<FMaterialCachedExpressionData>
	{
		FCachedExpressionDataBuilder Builder{.Replacements = Options.Replacements};
		// A failed caller still depends on the functions visited up to the conflict.
		// Retain those stamps for recovery without publishing partial declarations.
		const auto Fail = [&](FMaterialProgramDiagnostic Error) {
			auto Failed = std::make_shared<FMaterialCachedExpressionData>();
			Failed->Functions = std::move(Builder.Data.Functions);
			Failed->Error = std::move(Error);
			return Failed;
		};
		std::vector<DMaterialFunctionInterface*> Roots;
		const auto* Material = Cast<DMaterial>(&Owner);
		if (Options.Preview) Roots.push_back(Options.Preview);
		else if (Material && Material->GetFunctionPreviewOutput().IsValid()) Roots.push_back(Material->GetFunctionPreviewSource());
		if (auto Local = Builder.AddOwner(Owner, Collection, Roots, Options); !Local)
			return Fail(std::move(Local.Diagnostics.front()));
		if (auto Result = Builder.VisitDependencies(Roots, Owner.GetObjectPath()); !Result)
			return Fail(std::move(Result.Diagnostics.front()));
		for (size_t Index = 0; Index < Builder.Data.Parameters.size(); ++Index)
			if (const auto* Source = Builder.Sources[Index].Owner; Source != &Owner)
				Builder.Data.Parameters[Index].DeclarationPath = Source->GetObjectPath();
		// A rebuilt graph with no dependencies has the same key as a new material.
		if (Builder.FunctionIds.empty() && Builder.CollectionLayouts.empty())
			return std::make_shared<FMaterialCachedExpressionData>(std::move(Builder.Data));
		FByteBuffer DependenciesStorage;
		FMemoryWriter Dependencies(DependenciesStorage);
		Dependencies.WriteInteger<uint32>(static_cast<uint32>(Builder.FunctionIds.size()));
		for (const auto& Id : Builder.FunctionIds) Dependencies.WriteGuid(Id);
		Dependencies.WriteInteger<uint32>(static_cast<uint32>(Builder.CollectionLayouts.size()));
		for (const auto& [Id, Schema, Version, Layout] : Builder.CollectionLayouts)
		{
			Dependencies.WriteGuid(Id);
			Dependencies.WriteInteger<uint32>(Schema);
			Dependencies.WriteInteger<uint32>(Version);
			Dependencies.WriteGuid(Layout);
		}
		Builder.Data.DependencyHash = FXxHash128::HashBuffer(DependenciesStorage);
		return std::make_shared<FMaterialCachedExpressionData>(std::move(Builder.Data));
	}
}
#endif
