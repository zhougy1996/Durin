#include "MaterialExpressionParameters.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionDescription.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Misc/UnifiedError.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Materials/MaterialParameterCollection.h"
#include "MaterialGraph.h"
#include "MaterialGraphEditInternals.h"
#include "Materials/MaterialExpressionInputs.h"
#include "MaterialGraphExpressionRegistry.h"
#include "MaterialGraphCommands.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "MaterialGraphValueTypes.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;

	namespace
	{
		auto LoadCreationFunction(const std::string& Name) -> DMaterialFunctionInterface*
		{
			FTopLevelAssetPath Path;
			if (!FTopLevelAssetPath::TryCreateWithDiagnostic(Name, Path)) return nullptr;
			return LoadObject<DMaterialFunctionInterface>(Path);
		}
	}
	auto FMaterialGraphSchema::ForOwner(const DObject& Owner) -> const FMaterialGraphSchema&
	{
		static const FMaterialSchema Material;
		static const FMaterialFunctionSchema Function;
		if (Cast<DMaterialFunction>(&Owner)) return Function;
		if (Cast<DMaterial>(&Owner)) return Material;
		check(false); std::terminate();
	}

	auto FMaterialGraphSchema::AllowsCreation(const DObject& Owner, const FMaterialGraphCreationAction& Action,
		std::optional<EMaterialProgramValueType> Source) const -> bool
	{
		if (const auto* Entry = std::get_if<FMaterialGraphCatalogEntry>(&Action.Payload))
		{
			const auto* Class = Entry->ExpressionClass;
			if (!Class || !Class->IsChildOf(DMaterialExpression::StaticClass())) return false;
			const auto* Default = Cast<DMaterialExpression>(Class->GetDefaultObject());
			if (!Default || !Default->IsAllowedIn(&Owner)) return false;
			if (!Source) return true;
			return AcceptsCreationSource(*Default, *Source);
		}
		if (const auto* Port = std::get_if<FMaterialGraphPortCreation>(&Action.Payload))
			return HasFunctionPorts() && Port->Type <= EMaterialProgramValueType::MaterialAttributes
				&& (!Source || (Port->bOutput && AcceptsPort(Port->Type, *Source)));
		if (std::holds_alternative<FMaterialGraphCollectionParameterCreation>(Action.Payload)) return !Source;
		return true; // Function calls use the signature of the loaded asset.
	}

	auto FMaterialGraphSchema::CanCreate(const DObject& Owner, const FMaterialGraphCreationAction& Action,
		std::optional<EMaterialProgramValueType> SourceType) const -> bool
	{
		if (!AllowsCreation(Owner, Action, SourceType)) return false;
		if (!std::holds_alternative<std::string>(Action.Payload)) return true;
		if (!SourceType) return true;
		const auto Loaded = LoadCreationFunction(std::get<std::string>(Action.Payload));
		return Loaded && std::ranges::any_of(Loaded->GetFunctionSignature().Inputs,
			[&](const auto& Port) { return FMaterialGraphSchema::AcceptsPort(Port.Type, *SourceType); });
	}
	auto FMaterialGraphCreationAction::PerformAction(DMaterialGraph& Graph, int32 X, int32 Y,
		const FMaterialGraphPin* Pin, bool bShouldTransact,
			std::vector<DMaterialGraphNode*>* AuxiliaryNodes) const -> DMaterialGraphNode*
	{
		if (AuxiliaryNodes) AuxiliaryNodes->clear();
		if (!CanApplyEditorEdit()) return nullptr;
		const auto* Owner = Graph.GetMaterialOrFunction();
		if (!Owner) return nullptr;
		FMaterialProgramLink Source;
		std::optional<EMaterialProgramValueType> SourceType;
		if (Pin)
		{
			const auto* Node = Pin->GetOwningNode();
			if (Pin->Direction != EMaterialGraphPinDirection::Output || Graph.FindNode(Node->GetView().Node.Id) != Node
				|| Node->GetOutputPin(Pin->DisplayIndex) != Pin)
				return nullptr;
			const auto& Output = Node->GetView().Outputs[Pin->DisplayIndex];
			SourceType = Output.Type;
			Source = {Node->GetView().Node.Id, Output.OutputIndex, Output.PortId};
		}
		if (!Graph.GetSchema().AllowsCreation(*Owner, *this, SourceType))
			return nullptr;
		if (const auto* Entry = std::get_if<FMaterialGraphCatalogEntry>(&Payload))
			return Graph.CreateCatalogNode(Entry->ExpressionClass, X, Y, Pin, bShouldTransact, AuxiliaryNodes);
		if (const auto* Spec = std::get_if<FMaterialGraphPortCreation>(&Payload))
		{
			const auto* Function = Cast<DMaterialFunction>(Graph.GetMaterialOrFunction());
			if (!Function) return nullptr;
			const auto& Signature = Function->GetFunctionSignature();
			const auto& Ports = Spec->bOutput ? Signature.Outputs : Signature.Inputs;
			FMaterialFunctionPort Port;
			Port.Type = Spec->Type;
			for (uint32 Index = 1;; ++Index)
			{
				Port.Name = std::format("{} {}", Spec->bOutput ? "Output" : "Input", Index);
				if (std::ranges::none_of(Ports, [&](const auto& Existing) { return Existing.Name == Port.Name; })) break;
			}
			if (!Spec->bOutput)
				Port.Default.Kind = Port.Type == EMaterialProgramValueType::MaterialAttributes ? EMaterialFunctionDefaultKind::MaterialAttributes
					: Port.Type == EMaterialProgramValueType::Texture2D ? EMaterialFunctionDefaultKind::Texture
					: EMaterialFunctionDefaultKind::Numeric;
			return Graph.AddPort(Spec->bOutput, Port, Source, X, Y, bShouldTransact);
		}
		if (const auto* Spec = std::get_if<
			FMaterialGraphCollectionParameterCreation>(&Payload))
		{
			FTopLevelAssetPath Path;
			if (!FTopLevelAssetPath::TryCreateWithDiagnostic(
				Spec->CollectionPath, Path))
				return nullptr;
			auto Loaded = LoadObject<DMaterialParameterCollection>(Path);
			if (!Loaded) return nullptr;
			if (!Loaded->FindDeclaration(Spec->ParameterId))
				return nullptr;
			TStrongObjectPtr<DMaterialExpressionCollectionParameter> Expression(
				NewRegisteredMaterialExpression<DMaterialExpressionCollectionParameter>());
			if (!Expression) return nullptr;
			Expression->Collection = Loaded;
			Expression->ParameterId = Spec->ParameterId;
			return Graph.CreateExpression(*Expression, X, Y, bShouldTransact);
		}
		auto* Function = LoadCreationFunction(std::get<std::string>(Payload));
		if (!Function) return nullptr;
		std::vector<FMaterialFunctionInputBinding> Inputs;
		if (SourceType)
		{
			for (const auto& Port : Function->GetFunctionSignature().Inputs)
				if (FMaterialGraphSchema::AcceptsPort(Port.Type, *SourceType)) { Inputs.push_back({Port.Id, Port.Type, Source}); break; }
			if (Inputs.empty()) return nullptr;
		}
		return Graph.InsertFunctionCall(*Function, X, Y, Inputs, bShouldTransact);
	}
	auto DMaterialGraph::GetCreatedNode(const FGuid& Id) -> DMaterialGraphNode*
	{
		if (auto* Node = FindNode(Id)) return Node;
		// An outer change batch can defer the notification that normally creates these nodes.
		if (Owner.IsValid())
		{
			RefreshNodes();
			if (auto* Node = FindNode(Id)) return Node;
		}
		return nullptr;
	}

	auto DMaterialGraph::AddPort(bool bOutput, FMaterialFunctionPort Port,
		FMaterialProgramLink Source, int32 X, int32 Y, bool bShouldTransact) -> DMaterialGraphNode*
	{
		if (!CanApplyEditorEdit()) return nullptr;
		if (!Owner.IsValid()) return nullptr;
		auto* Function = Cast<DMaterialFunction>(Owner.Get());
		if (!Function) return nullptr;
		auto Candidate = Function->GetExpressionCollection();
		FProposedCallOutputs Outputs;
		if (!Port.Id.IsValid()) Port.Id = FGuid::NewGuid();
		const auto NodeId = FGuid::NewGuid();
		if (bOutput)
		{
			auto* Terminal = NewRegisteredMaterialExpression<DMaterialExpressionFunctionOutput>();
			if (!Terminal) return nullptr;
			Terminal->Id = NodeId; Terminal->Port = std::move(Port);
			auto* Upstream = FindMaterialExpression(Candidate.Expressions, Source.SourceNodeId);
			if (Source.SourceNodeId.IsValid() && !Upstream) return nullptr;
			Terminal->Source = ResolveGraphOutput(Upstream, Source.SourceOutputIndex, Source.SourceOutputId, Outputs);
			SetNodeLayout(*Terminal, X, Y);
			Candidate.Expressions.emplace_back(Terminal);
		}
		else
		{
			auto* Terminal = NewRegisteredMaterialExpression<DMaterialExpressionFunctionInput>();
			if (!Terminal) return nullptr;
			Terminal->Id = NodeId; Terminal->Port = std::move(Port);
			SetNodeLayout(*Terminal, X, Y);
			Candidate.Expressions.emplace_back(Terminal);
		}
		auto Result = CommitGraphEdit(*Function, bShouldTransact,
			bOutput ? "Add Function Output" : "Add Function Input", Candidate, nullptr, {}, std::move(Outputs));
		if (!Result) return nullptr;
		return GetCreatedNode(NodeId);
	}

	auto DMaterialGraph::RemovePort(bool bOutput, const FGuid& PortId,
		bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		if (!Owner.IsValid()) return RejectCommand("The material graph owner is no longer available.");
		auto* Function = Cast<DMaterialFunction>(Owner.Get());
		if (!Function) return RejectCommand("Only function documents have an interface.");
		auto Candidate = Function->GetExpressionCollection();
		const auto Removed = std::erase_if(Candidate.Expressions, [&](const auto& Expression) {
			if (bOutput)
			{
				const auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Expression.Get());
				return Terminal && Terminal->Port.Id == PortId;
			}
			const auto* Terminal = Cast<DMaterialExpressionFunctionInput>(Expression.Get());
			return Terminal && Terminal->Port.Id == PortId;
		});
		if (!Removed) return {.Status = EMaterialGraphCommandStatus::NoChange};
		return CommitGraphEdit(*Function, bShouldTransact, "Remove Function Port", Candidate);
	}

	auto DMaterialGraph::CreateCatalogNode(DClass* ExpressionClass, int32 X, int32 Y,
		const FMaterialGraphPin* Source, bool bShouldTransact, std::vector<DMaterialGraphNode*>* AuxiliaryNodes) -> DMaterialGraphNode*
	{
		const auto* Description = FindMaterialExpressionDescription(ExpressionClass);
		if (!Description || !CanCreateMaterialExpressionDirectly(*Description))
			return nullptr;
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner.Get())};
		FProposedCallOutputs Outputs;
		FMaterialExpressionInput FirstInput;
		if (Source)
		{
			auto* Node = Source->GetOwningNode();
			auto* Expression = Node->GetMaterialExpression();
			const auto& Output = Node->GetView().Outputs[Source->DisplayIndex];
			if (Source->SourceIndex >= 0) FirstInput.Connect(Source->SourceIndex, Expression);
			else
			{
				FirstInput = ResolveGraphOutput(Expression, 0, Output.PortId, Outputs);
				if (FirstInput.OutputIndex < 0) return nullptr;
			}
		}
		auto MakeUniqueStaticBoolName = [&]() {
			const std::string BaseName = "StaticBool";
			FName Name(BaseName);
			for (uint32 Suffix = 1; std::ranges::any_of(Candidate.Expressions, [&](const auto& Value) {
				const auto* Declaration = Cast<DMaterialExpressionStaticBool>(Value.Get());
				return Declaration && Declaration->Name == Name;
			}); ++Suffix)
				Name = FName(std::format("{}{}", BaseName, Suffix));
			return Name;
		};
		FGuid GeneratedStaticBoolId;
		if (ExpressionClass == DMaterialExpressionStaticSwitch::StaticClass()
			&& !FirstInput.IsConnected())
		{
			TStrongObjectPtr<DMaterialExpressionStaticBool> Condition(
				NewRegisteredMaterialExpression<DMaterialExpressionStaticBool>());
			if (!Condition) return nullptr;
			Condition->Id = GeneratedStaticBoolId = FGuid::NewGuid();
			Condition->DeclarationId = FGuid::NewGuid();
			Condition->Name = MakeUniqueStaticBoolName();
			FirstInput = {Condition.Get()};
			SetNodeLayout(*Condition, X - 220, Y, "StaticBool");
			Candidate.Expressions.emplace_back(Condition.Get());
		}
		TStrongObjectPtr<DMaterialExpression> Expression(NewRegisteredMaterialExpression(ExpressionClass));
		if (!Expression) return nullptr;
		if (!Expression->IsAllowedIn(Owner.Get()))
			return nullptr;
		if (FirstInput.IsConnected() && !Expression->GetInput(0))
			return nullptr;
		Expression->Id = FGuid::NewGuid();
		if (auto* Declaration = Cast<DMaterialExpressionStaticBool>(Expression.Get()))
		{
			Declaration->DeclarationId = FGuid::NewGuid();
			Declaration->Name = MakeUniqueStaticBoolName();
		}
		std::string DisplayName;
		if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
		{
			Parameter->Metadata.Id = FGuid::NewGuid();
			const std::string BaseName = Cast<DMaterialExpressionTextureParameter>(Parameter) ? "TextureParameter"
				: Parameter->GetParameterDefinition().Type == EMaterialParameterType::Vector4 ? "Float4Parameter" : "FloatParameter";
			Parameter->Metadata.Name = FName(BaseName);
			const auto* Material = Cast<DMaterial>(Owner.Get());
			for (uint32 Suffix = 1; Material->FindParameterDefinition(Parameter->Metadata.Name); ++Suffix)
				Parameter->Metadata.Name = FName(std::format("{}{}", BaseName, Suffix));
			DisplayName = Parameter->Metadata.DisplayName = Parameter->Metadata.Name.ToString();
		}
		bool bMissingRequiredInput = false;
		if (auto* Blend = Cast<DMaterialExpressionBlendMaterialAttributes>(Expression.Get())) Blend->B = FirstInput;
		VisitMaterialExpressionInputs(*Expression, [&](uint32 Index, FMaterialExpressionInput& Input) {
			if (Index == 0 && FirstInput.IsConnected()) Input = FirstInput;
			if (!Cast<DMaterialExpressionNumeric>(Expression.Get()) && !Input.IsConnected() && Expression->IsInputConnectionRequired(static_cast<int32>(Index)))
				bMissingRequiredInput = true;
		});
		if (bMissingRequiredInput) return nullptr;
		const auto Id = Expression->Id;
		SetNodeLayout(*Expression, X, Y, std::move(DisplayName));
		Candidate.Expressions.emplace_back(Expression.Get());
		auto Result = CommitGraphEdit(*Owner.Get(), bShouldTransact, "Create Graph Expression", Candidate, nullptr, {}, std::move(Outputs));
		if (!Result) return nullptr;
		auto Primary = GetCreatedNode(Id);
		if (Primary && AuxiliaryNodes && GeneratedStaticBoolId.IsValid())
		{
			auto Condition = GetCreatedNode(GeneratedStaticBoolId);
			if (!Condition) return Condition;
			AuxiliaryNodes->push_back(Condition);
		}
		return Primary;
	}

	auto DMaterialGraph::CreateExpression(const DMaterialExpression& Expression, int32 X, int32 Y,
		bool bShouldTransact) -> DMaterialGraphNode*
	{
		if (!CanApplyEditorEdit()) return nullptr;
		if (!Owner.IsValid()) return nullptr;
		if (!Expression.IsAllowedIn(Owner.Get())) return nullptr;
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner.Get())};
		const auto Duplicated = DuplicateObject(&Expression, GetTransientPackage(), NAME_None);
		if (!Duplicated) return nullptr;
		auto* Copy = *Duplicated;
		Candidate.Expressions.emplace_back(Copy);
		Copy->Id = FGuid::NewGuid();
		const auto Id = Copy->Id;
		if (auto* Parameter = Cast<DMaterialExpressionParameter>(Copy))
		{
			if (const auto Error = ResolveParameterExpression(*Owner.Get(), Candidate.Expressions, *Parameter); !Error) return nullptr;
		}
		SetNodeLayout(*Copy, X, Y);
		auto Result = CommitGraphEdit(*Owner.Get(), bShouldTransact, "Create Graph Expression", Candidate);
		if (!Result) return nullptr;
		return GetCreatedNode(Id);
	}

	auto DMaterialGraph::ReplaceExpression(const DMaterialExpression& Expression,
		bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		if (!Owner.IsValid()) return RejectCommand("The material graph owner is no longer available.");
		if (!Expression.IsAllowedIn(Owner.Get())) return RejectCommand("This expression is not supported by the graph.");
		const auto Duplicated = DuplicateObject(&Expression, GetTransientPackage(), NAME_None);
		if (!Duplicated) return RejectCommand(ToString(Duplicated.error()));
		TStrongObjectPtr<DMaterialExpression> Replacement(Duplicated.value());
		return CommitExpressionReplacement(*Owner.Get(), *Replacement, bShouldTransact);
	}

	auto DMaterialGraph::InsertFunctionCall(DMaterialFunctionInterface& Function,
		int32 X, int32 Y, bool bShouldTransact) -> DMaterialGraphNode*
	{
		return InsertFunctionCall(Function, X, Y, {}, bShouldTransact);
	}

	auto DMaterialGraph::InsertFunctionCall(DMaterialFunctionInterface& Function,
		int32 X, int32 Y, std::span<const FMaterialFunctionInputBinding> Inputs,
		bool bShouldTransact) -> DMaterialGraphNode*
	{
		if (!CanApplyEditorEdit()) return nullptr;
		if (!Owner.IsValid()) return nullptr;
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner.Get())};
		std::vector<FMaterialFunctionOwnerStamp> Closure;
		const std::array<DMaterialFunctionInterface*, 1> Roots{&Function};
		auto Validation = ValidateMaterialFunctionDependencies(Roots, Closure, EMaterialFunctionValidationMode::Editing);
		if (!Validation) return nullptr;
		if (std::ranges::any_of(Closure, [&](const auto& Dependency) { return Dependency.AssetPath == Owner.Get()->GetObjectPath(); }))
			return nullptr;
		const FGuid Id = FGuid::NewGuid();
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewRegisteredMaterialExpression<DMaterialExpressionFunctionCall>());
		if (!Call) return nullptr;
		Call->Id = Id;
		if (!Call->SetMaterialFunction(&Function)) return nullptr;
		std::unordered_set<FGuid> BoundInputs;
		FProposedCallOutputs Outputs;
		for (const auto& Input : Inputs)
		{
			auto* Source = FindMaterialExpression(FMaterialExpressionEditing::GetExpressions(*Owner.Get()), Input.Source.SourceNodeId);
			if (Input.Source.SourceNodeId.IsValid() && !Source) return nullptr;
			FMaterialExpressionFunctionInputBinding Binding{Input.InputId, Input.ExpectedType,
				ResolveGraphOutput(Source, Input.Source.SourceOutputIndex, Input.Source.SourceOutputId, Outputs)};
			if (Input.Default.Kind != EMaterialInputDefaultKind::None)
			{
				const auto Count = static_cast<size_t>(Input.Default.Type) + 1;
				const std::array Values{Input.Default.Literal.X, Input.Default.Literal.Y, Input.Default.Literal.Z, Input.Default.Literal.W};
				if (Count > Values.size()) return nullptr;
				Binding.InputDefault.assign(Values.begin(), Values.begin() + Count);
			}
			const auto Slot = std::ranges::find(Call->FunctionInputs, Input.InputId, &FMaterialExpressionFunctionInputBinding::InputId);
			if (Slot == Call->FunctionInputs.end() || !BoundInputs.insert(Input.InputId).second)
				return nullptr;
			*Slot = std::move(Binding);
		}
		Validation = ValidateMaterialFunctionCallSignature(*Call.Get(), Function.GetFunctionSignature(), EMaterialFunctionValidationMode::Editing);
		if (!Validation) return nullptr;
		Candidate.Expressions.emplace_back(Call.Get());
		SetNodeLayout(*Call, X, Y);
		auto Result = CommitGraphEdit(*Owner.Get(), bShouldTransact, "Insert Function Call", Candidate, nullptr, {}, std::move(Outputs));
		if (!Result) return nullptr;
		return GetCreatedNode(Id);
	}

}
