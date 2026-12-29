#include "MaterialExpressionParameters.h"
#include "MaterialGraphOperations.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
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
#include "MaterialGraphSchema.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Texture/Texture2D.h"
#include "MaterialGraphEditInternals.h"
#include "Materials/MaterialExpressionInputs.h"
#include "MaterialGraphExpressionRegistry.h"
#include "MaterialGraphCommands.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "MaterialGraphValueTypes.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/AssetPicker.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;

	namespace
	{
		auto InitializeParameter(DMaterialExpressionParameter& Parameter, const DMaterial& Material, std::string_view BaseName) -> void
		{
			auto& Metadata = Parameter.Metadata;
			Metadata.Id = FGuid::NewGuid();
			Metadata.Name = UniqueParameterName(Material, BaseName);
			Metadata.DisplayName = Metadata.Name.ToString();
		}

		auto LoadCreationFunction(const std::string& Name) -> DMaterialFunctionInterface*
		{
			FTopLevelAssetPath Path;
			if (!FTopLevelAssetPath::TryCreateWithDiagnostic(Name, Path)) return nullptr;
			return LoadObject<DMaterialFunctionInterface>(Path);
		}

		auto IsLiveCreationPin(const DMaterialGraph& Graph, const FMaterialGraphPin& Pin) -> bool
		{
			const auto* Node = Pin.GetOwningNode();
			return Node && Graph.FindNode(Node->GetView().Node.Id) == Node && Node->FindPinById(Pin.GetId()) == &Pin;
		}
		auto FirstCompatibleOutput(const DMaterialExpression& Expression, const FMaterialGraphPinView& Input)
			-> std::optional<FExpressionOutputPin>
		{
			for (int32 Index = 0; auto Pin = GetExpressionOutputPin(Expression, Index); ++Index)
				if (FMaterialGraphSchema::IsConnectionTypeCompatible(Input, Pin->Output.Type)) return Pin;
			return {};
		}

		// Stage the downstream write with the new member. Cancelling or failing validation
		// must never disconnect an occupied input or leave an orphan expression.
		auto CommitCreation(DObject& Owner, FMaterialExpressionCollection& Candidate, DMaterialExpression& Created,
			const FMaterialGraphPin* From, bool Transact, FProposedCallOutputs Outputs = {}) -> bool
		{
			std::optional<FMaterialRootInputs> Root;
			FProposedLinks Links;
			if (From && From->Direction == EMaterialGraphPinDirection::Input)
			{
				auto* Node = From->GetOwningNode();
				const auto& Input = Node->GetView().Inputs[From->DisplayIndex];
				auto Output = FirstCompatibleOutput(Created, Input);
				if (!Output) return false;
				auto Link = ResolveGraphOutput(&Created, Output->SourceIndex, Output->Output.PortId, Outputs);
				if (Link.OutputIndex < 0) return false;
				if (Input.MaterialProperty)
				{
					Root = Cast<DMaterial>(&Owner)->CaptureRootInputs();
					auto* Target = Root->GetExpressionInputForProperty(*Input.MaterialProperty);
					if (!Target) return false;
					*Target = Link;
				}
				else
				{
					auto* Expression = Node->GetMaterialExpression();
					if (!Expression) return false;
					FMaterialExpressionInput* Target = nullptr;
					if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression))
					{
						const auto Binding = Call->FindInputBindingIndex(Input.PortId);
						if (Binding >= 0) Target = &Call->FunctionInputs[Binding].Input;
					}
					else Target = Expression->GetInput(From->SourceIndex);
					if (!Target) return false;
					Links.emplace(Target, Link);
				}
			}
			return CommitGraphEdit(Owner, Transact, "Create Graph Expression", Candidate,
				Root ? &*Root : nullptr, std::move(Links), std::move(Outputs)).DidChange();
		}
	}
	auto FMaterialGraphSchema::DroppedAssetOnGraph(DMaterialGraph& Graph, DObject& Asset, int32 X, int32 Y) const -> DMaterialGraphNode*
	{
		if (auto* Function = Cast<DMaterialFunctionInterface>(&Asset))
			return Graph.InsertFunctionCall(*Function, X, Y);

		auto* Texture = Cast<DTexture2D>(&Asset);
		auto* Material = Cast<DMaterial>(Graph.GetMaterialOrFunction());
		if (!Texture || !Material || !CanOwnParameters()) return nullptr;
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(
			NewRegisteredMaterialExpression<DMaterialExpressionTextureSampleParameter2D>());
		if (!Sample) return nullptr;
		InitializeParameter(*Sample, *Material, Texture->GetName());
		Sample->DefaultValue.Texture = Texture;
		Sample->TextureUsage = Texture->GetUsage();
		if (Sample->TextureUsage == ETextureUsage::Normal)
			Sample->DefaultValue.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		return Graph.CreateExpression(*Sample, X, Y);
	}

	auto FMaterialGraphSchema::GetGraphContextActions(const DMaterialGraph& Graph,
		const FMaterialGraphPin* Source) const -> std::vector<FMaterialGraphCreationAction>
	{
		const auto* Owner = Graph.GetMaterialOrFunction();
		if (!Owner) return {};
		std::optional<EMaterialProgramValueType> Type;
		const FMaterialGraphPinView* Destination = nullptr;
		if (Source)
		{
			if (!IsLiveCreationPin(Graph, *Source)) return {};
			const auto& View = Source->GetOwningNode()->GetView();
			if (Source->Direction == EMaterialGraphPinDirection::Input)
				Destination = &View.Inputs[Source->DisplayIndex];
			else Type = View.Outputs[Source->DisplayIndex].Type;
		}
		std::vector<FMaterialGraphCreationAction> Actions;
		for (const auto& Description : GetMaterialExpressionDescriptions())
			if (Description.bShowInPalette && CanCreateMaterialExpressionDirectly(Description))
				Actions.push_back(MakeCreationAction(Description.ExpressionClass));
		std::ranges::stable_sort(Actions, [](const auto& A, const auto& B) {
			return std::tie(A.Category, A.Name) < std::tie(B.Category, B.Name);
		});
		for (bool Output : {false, true})
			Actions.push_back(MakePortCreationAction(Output, Destination ? Destination->SourceType : Type.value_or(EMaterialProgramValueType::Float)));
		std::vector<std::string> Paths;
		for (const auto& [AssetPath, Asset] : CaptureAssetQuerySnapshot().Assets)
		{
			if (Asset.IsRedirector()) continue;
			auto* Class = FindClassByQualifiedName(Asset.AssetClassName);
			if (AssetPicker::MatchesClass(Class, DMaterialFunctionInterface::StaticClass(), EAssetClassPolicy::Derived))
				Paths.push_back(Asset.AssetPath.ToString());
			if (Type || !AssetPicker::MatchesClass(Class, DMaterialParameterCollection::StaticClass(), EAssetClassPolicy::Exact)) continue;
			auto Loaded = LoadObject<DMaterialParameterCollection>(Asset.AssetPath);
			if (!Loaded) continue;
			TStrongObjectPtr<DMaterialExpressionCollectionParameter> Probe;
			if (Destination)
			{
				Probe = TStrongObjectPtr<DMaterialExpressionCollectionParameter>(NewRegisteredMaterialExpression<DMaterialExpressionCollectionParameter>());
				if (!Probe) continue;
				Probe->Collection = Loaded;
			}
			for (const auto& Declaration : Loaded->GetDeclarations())
			{
				if (Probe)
				{
					Probe->ParameterId = Declaration.Id;
					if (!FirstCompatibleOutput(*Probe.Get(), *Destination)) continue;
				}
				Actions.push_back(MakeCollectionParameterCreationAction(Asset.AssetPath.ToString(), Declaration.Id,
					Declaration.DisplayName.empty() ? Declaration.Name.ToString() : Declaration.DisplayName));
			}
		}
		std::ranges::sort(Paths);
		for (const auto& Path : Paths) Actions.push_back(MakeFunctionCreationAction(Path));
		std::erase_if(Actions, [&](const auto& Action) {
			if (!CanCreate(*Owner, Action, Type)) return true;
			if (!Destination) return false;
			if (const auto* ExpressionClass = std::get_if<DClass*>(&Action.Payload))
				return !FirstCompatibleOutput(*Cast<DMaterialExpression>((*ExpressionClass)->GetDefaultObject()), *Destination);
			if (const auto* Port = std::get_if<FMaterialGraphPortCreation>(&Action.Payload))
				return Port->bOutput || !IsConnectionTypeCompatible(*Destination, Port->Type);
			if (const auto* Path = std::get_if<std::string>(&Action.Payload))
			{
				const auto* Function = LoadCreationFunction(*Path);
				return !Function || std::ranges::none_of(Function->GetFunctionSignature().Outputs,
					[&](const auto& Output) { return IsConnectionTypeCompatible(*Destination, Output.Type); });
			}
			return false;
		});
		return Actions;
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
		if (const auto* ExpressionClass = std::get_if<DClass*>(&Action.Payload))
		{
			const auto* Class = *ExpressionClass;
			if (!Class || !Class->IsChildOf(DMaterialExpression::StaticClass())) return false;
			const auto* Default = Cast<DMaterialExpression>(Class->GetDefaultObject());
			if (!Default || !CanCreateExpression(*Default, &Owner, CanOwnParameters())) return false;
			if (!Source) return true;
			return AcceptsCreationSource(*Default, *Source);
		}
		if (const auto* Port = std::get_if<FMaterialGraphPortCreation>(&Action.Payload))
			return HasFunctionPorts() && std::ranges::contains(FunctionPortTypes, Port->Type)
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
		auto* Owner = Graph.GetMaterialOrFunction();
		if (!Owner) return nullptr;
		FMaterialProgramLink Source;
		std::optional<EMaterialProgramValueType> SourceType;
		if (Pin && !IsLiveCreationPin(Graph, *Pin)) return nullptr;
		const bool Reverse = Pin && Pin->Direction == EMaterialGraphPinDirection::Input;
		if (Pin && !Reverse)
		{
			const auto* Node = Pin->GetOwningNode();
			const auto& Output = Node->GetView().Outputs[Pin->DisplayIndex];
			SourceType = Output.Type;
			Source = {Node->GetView().Node.Id, Output.OutputIndex, Output.PortId};
		}
		if (!Graph.GetSchema().AllowsCreation(*Owner, *this, SourceType))
			return nullptr;
		if (const auto* ExpressionClass = std::get_if<DClass*>(&Payload))
			return Graph.CreateCatalogNode(*ExpressionClass, X, Y, Pin, bShouldTransact, AuxiliaryNodes);
		auto CreateUpstream = [&](DMaterialExpression& Expression) -> DMaterialGraphNode* {
			if (!CanCreateExpression(Expression, Owner, Graph.GetSchema().CanOwnParameters())) return nullptr;
			FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner)};
			Expression.Id = FGuid::NewGuid();
			SetNodeLayout(Expression, X, Y);
			Candidate.Expressions.emplace_back(&Expression);
			if (!CommitCreation(*Owner, Candidate, Expression, Pin, bShouldTransact)) return nullptr;
			return Graph.GetCreatedNode(Expression.Id);
		};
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
			if (!Spec->bOutput) Port.Default.Kind = InitialFunctionDefault(Port.Type);
			if (Reverse)
			{
				if (Spec->bOutput) return nullptr;
				auto* Terminal = NewRegisteredMaterialExpression<DMaterialExpressionFunctionInput>();
				if (!Terminal) return nullptr;
				Port.Id = FGuid::NewGuid();
				Terminal->Port = std::move(Port);
				return CreateUpstream(*Terminal);
			}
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
			if (Reverse) return CreateUpstream(*Expression);
			return Graph.CreateExpression(*Expression, X, Y, bShouldTransact);
		}
		auto* Function = LoadCreationFunction(std::get<std::string>(Payload));
		if (!Function) return nullptr;
		if (Reverse)
		{
			if (Cast<DMaterial>(Owner))
			{
				const std::array<DMaterialFunctionInterface*, 1> Roots{Function};
				if (!ValidateMaterialFunctionDependencies(Roots)) return nullptr;
			}
			auto* Call = NewRegisteredMaterialExpression<DMaterialExpressionFunctionCall>();
			if (!Call || !Call->SetMaterialFunction(Function)) return nullptr;
			return CreateUpstream(*Call);
		}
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
		if (Source && Source->Direction == EMaterialGraphPinDirection::Output)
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
		if (!CanCreateExpression(*Expression, Owner.Get(), GetSchema().CanOwnParameters()))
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
			const std::string_view BaseName = Cast<DMaterialExpressionTextureParameter>(Parameter) ? "TextureParameter"
				: Parameter->GetParameterDefinition().Type == EMaterialParameterType::Vector4 ? "Float4Parameter" : "FloatParameter";
			auto* Material = Cast<DMaterial>(Owner.Get());
			if (!Material) return nullptr;
			InitializeParameter(*Parameter, *Material, BaseName);
			DisplayName = Parameter->Metadata.DisplayName;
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
		if (!CommitCreation(*Owner.Get(), Candidate, *Expression.Get(), Source, bShouldTransact, std::move(Outputs))) return nullptr;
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
		if (!CanCreateExpression(Expression, Owner.Get(), GetSchema().CanOwnParameters())) return nullptr;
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
		if (!CanCreateExpression(Expression, Owner.Get(), GetSchema().CanOwnParameters())) return RejectCommand("This expression is not supported by the graph.");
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
		// Function graphs validate all proposed calls together at commit.
		if (Cast<DMaterial>(Owner.Get()))
		{
			const std::array<DMaterialFunctionInterface*, 1> Roots{&Function};
			if (!ValidateMaterialFunctionDependencies(Roots)) return nullptr;
		}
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
			if (!Source) return nullptr;
			const auto Slot = std::ranges::find(Call->FunctionInputs, Input.InputId, &FMaterialExpressionFunctionInputBinding::InputId);
			if (Slot == Call->FunctionInputs.end() || Slot->ExpectedType != Input.ExpectedType || !BoundInputs.insert(Input.InputId).second)
				return nullptr;
			Slot->Input = ResolveGraphOutput(Source, Input.Source.SourceOutputIndex, Input.Source.SourceOutputId, Outputs);
		}
		Candidate.Expressions.emplace_back(Call.Get());
		SetNodeLayout(*Call, X, Y);
		auto Result = CommitGraphEdit(*Owner.Get(), bShouldTransact, "Insert Function Call", Candidate, nullptr, {}, std::move(Outputs));
		if (!Result) return nullptr;
		return GetCreatedNode(Id);
	}

}
