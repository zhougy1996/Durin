#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphExpressionRegistry.h"
#include "DObject/Package.h"
#include "MaterialGraph.h"
#include "MaterialGraphCommands.h"
#include "MaterialEditingOperations.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialFunctionValidation.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Graph/MaterialGraphValueTypes.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		template<class T>
		auto EditNodeExpression(DMaterialGraphNode& Node, auto Apply, bool Transact = true) -> FMaterialGraphCommandResult
		{
			using namespace GraphEditInternals;
			if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
			auto* Graph = Cast<DMaterialGraph>(Node.GetOuter());
			auto* Source = Cast<T>(Node.GetMaterialExpression());
			if (!Graph || !Graph->GetMaterialOrFunction() || !Source || Graph->FindNode(Source->Id) != &Node)
				return RejectCommand("The expression is unavailable.");
			const auto Copy = DuplicateObject(Source, GetTransientPackage(), NAME_None);
			if (!Copy) return RejectCommand(ToString(Copy.error()));
			TStrongObjectPtr<T> Draft(*Copy);
			if (auto Result = Apply(*Draft); !Result) return Result;
			return CommitExpressionReplacement(*Graph->GetMaterialOrFunction(), *Draft, Transact);
		}

		auto GetTerminalPort(DMaterialExpression* Expression) -> FMaterialFunctionPort*
		{
			if (auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression)) return &Input->Port;
			if (auto* Output = Cast<DMaterialExpressionFunctionOutput>(Expression)) return &Output->Port;
			return nullptr;
		}
		auto SetExpressionLabels(FMaterialGraphNodeView& View, DMaterialExpression* Expression) -> void
		{
			if (View.Node.bMaterialOutput) return;
			if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression))
			{
				if (!Call->Function.IsValid()) { View.SecondaryLabel = "Missing function"; return; }
				View.FunctionPath = Call->Function->GetObjectPath();
				View.SecondaryLabel = View.PrimaryLabel;
				View.PrimaryLabel = Call->Function->GetName();
				return;
			}
			if (const auto* Port = GetTerminalPort(Expression))
			{
				View.SecondaryLabel = std::format("{} ({})", View.PrimaryLabel, GetProgramTypeName(Port->Type));
				if (!Port->Name.empty()) View.PrimaryLabel = Port->Name;
				return;
			}
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression))
			{
				View.SecondaryLabel = View.PrimaryLabel;
				View.PrimaryLabel = Parameter->Metadata.DisplayName.empty() ? Parameter->Metadata.Name.ToString() : Parameter->Metadata.DisplayName;
			}
			if (const auto* Mask = Cast<DMaterialExpressionComponentMask>(Expression))
			{
				View.PrimaryLabel += " ";
				const auto Channels = Mask->GetChannels();
				for (size_t Lane = 0; Lane < Channels.size(); ++Lane)
					if (Channels[Lane]) View.PrimaryLabel += "RGBA"[Lane];
			}
			if (!View.Node.GetParameterId().IsValid()) View.SecondaryLabel = View.Presentation.DisplayName;
		}

		auto DefaultView(std::span<const float> Values) -> FMaterialInputDefault {
			if (Values.empty() || Values.size() > 4) return {};
			FMaterialInputDefault Result{.Kind = EMaterialInputDefaultKind::Literal,
				.Type = static_cast<EMaterialProgramValueType>(Values.size() - 1)};
			const std::array Lanes{&Result.Literal.X, &Result.Literal.Y, &Result.Literal.Z, &Result.Literal.W};
			for (size_t Index = 0; Index < Values.size(); ++Index) *Lanes[Index] = Values[Index];
			return Result;
		}
	}

	auto DMaterialGraphNode::OnRenameNode(std::string NewName, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Graph = Cast<DMaterialGraph>(GetOuter());
		auto* Owner = Graph ? Graph->GetMaterialOrFunction() : nullptr;
		auto* Expression = GetMaterialExpression();
		if (!Owner || !Expression || !Expression->CanRenameNode()) return RejectCommand("The selected node cannot be renamed.");
		if (Expression->GetEditableName() == NewName) return {.Status = EMaterialGraphCommandStatus::NoChange};
		if (const auto* Terminal = GetTerminalPort(Expression))
		{
			auto Port = *Terminal;
			Port.Name = std::move(NewName);
			return SetFunctionPort(std::move(Port), bShouldTransact);
		}
		const auto Duplicated = DuplicateObject(Expression, GetTransientPackage(), NAME_None);
		if (!Duplicated) return RejectCommand(ToString(Duplicated.error()));
		TStrongObjectPtr<DMaterialExpression> Draft(Cast<DMaterialExpression>(*Duplicated));
		Draft->SetEditableName(std::move(NewName));
		return CommitExpressionReplacement(*Owner, *Draft, bShouldTransact);
	}

	auto DMaterialGraphNode::SetFunctionPort(FMaterialFunctionPort Port, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Graph = Cast<DMaterialGraph>(GetOuter());
		auto* Function = Graph ? Cast<DMaterialFunction>(Graph->GetMaterialOrFunction()) : nullptr;
		auto* Expression = GetMaterialExpression();
		auto* Target = GetTerminalPort(Expression);
		if (!Function || !Target || Target->Id != Port.Id) return RejectCommand("The function port is unavailable.");
		if (*Target == Port) return {.Status = EMaterialGraphCommandStatus::NoChange};
		auto Renamed = *Target;
		Renamed.Name = Port.Name;
		if (Renamed == Port)
		{
			auto Signature = Function->GetFunctionSignature();
			auto& Ports = Cast<DMaterialExpressionFunctionInput>(Expression) ? Signature.Inputs : Signature.Outputs;
			const auto Entry = std::ranges::find(Ports, Port.Id, &FMaterialFunctionPort::Id);
			if (Entry == Ports.end()) return RejectCommand("The function port is unavailable.");
			Entry->Name = Port.Name;
			if (auto Validation = ValidateMaterialFunctionSignature(Signature); !Validation)
				return RejectCommand("The function signature is invalid.", std::move(Validation.Diagnostics));
			return EditExpressions(*Function, bShouldTransact, "Rename Function Port", {&Expression, 1},
				[&] { Target->Name = std::move(Port.Name); });
		}
		const auto Duplicated = DuplicateObject(Expression, GetTransientPackage(), NAME_None);
		if (!Duplicated) return RejectCommand(ToString(Duplicated.error()));
		TStrongObjectPtr<DMaterialExpression> Draft(Cast<DMaterialExpression>(*Duplicated));
		*GetTerminalPort(Draft.Get()) = std::move(Port);
		return CommitExpressionReplacement(*Function, *Draft, bShouldTransact);
	}

	auto DMaterialGraphNode::SetConstantValue(const FMaterialParameterValue& Value, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Graph = Cast<DMaterialGraph>(GetOuter());
		auto* Owner = Graph ? Graph->GetMaterialOrFunction() : nullptr;
		if (!Owner) return RejectCommand("The material graph owner is no longer available.");
		auto* Expression = GetMaterialExpression();
		if (!Expression) return RejectCommand("The expression no longer exists.");
		if (Cast<DMaterialExpressionStaticBoolConstant>(Expression))
		{
			if (Value.GetType() != EMaterialParameterType::StaticSwitch) return RejectCommand("Expected a boolean value.");
			return EditNodeExpression<DMaterialExpressionStaticBoolConstant>(*this, [&](auto& Draft) -> FMaterialGraphCommandResult {
				Draft.Value = Value.GetStaticSwitch();
				return {};
			}, bShouldTransact);
		}
		if (Value.GetType() == EMaterialParameterType::StaticSwitch) return RejectCommand("Expected a numeric value.");
		if (!Cast<DMaterialExpressionScalarConstant>(Expression) && !Cast<DMaterialExpressionVector2Constant>(Expression)
			&& !Cast<DMaterialExpressionVector3Constant>(Expression) && !Cast<DMaterialExpressionVector4Constant>(Expression))
			return RejectCommand("The selected expression is not a constant.");
		const auto Literal = ReadParameterLiteral(Value);
		if (!std::isfinite(Literal.X) || !std::isfinite(Literal.Y) || !std::isfinite(Literal.Z) || !std::isfinite(Literal.W))
			return RejectCommand("Constant values must be finite.", {{.NodeId = Expression->Id, .Message = "Expression constant must be finite."}});

		const auto SetValue = [&]<class T>(const auto& NewValue) -> FMaterialGraphCommandResult {
			if (auto* Constant = Cast<T>(Expression))
			{
				if (Constant->Value == NewValue) return {.Status = EMaterialGraphCommandStatus::NoChange};
				if (auto Valid = ValidateGraphEdit(*Owner); !Valid) return Valid;
				return EditExpressions(*Owner, bShouldTransact, "Edit Constant Expression", std::array{Expression},
					[&] { Constant->Value = NewValue; });
			}
			TStrongObjectPtr<T> Replacement(NewObject<T>());
			Replacement->Id = Expression->Id;
			Replacement->Value = NewValue;
			return CommitExpressionReplacement(*Owner, *Replacement, bShouldTransact);
		};
		switch (Value.GetType())
		{
		case EMaterialParameterType::Scalar: return SetValue.operator()<DMaterialExpressionScalarConstant>(Value.GetScalar());
		case EMaterialParameterType::Vector2: return SetValue.operator()<DMaterialExpressionVector2Constant>(Value.GetVector2());
		case EMaterialParameterType::Vector: return SetValue.operator()<DMaterialExpressionVector3Constant>(Value.GetVector());
		case EMaterialParameterType::Vector4: return SetValue.operator()<DMaterialExpressionVector4Constant>(Value.GetVector4());
		default: return RejectCommand("Constants require a numeric value.");
		}
	}

	auto GraphEditInternals::SetParameterDefinition(DMaterialGraphNode& Node, const FMaterialParameterMetadata& Definition)
		-> FMaterialGraphCommandResult
	{
		auto* Graph = Cast<DMaterialGraph>(Node.GetOuter());
		auto* Material = Graph ? Cast<DMaterial>(Graph->GetMaterialOrFunction()) : nullptr;
		auto* Source = Cast<DMaterialExpressionParameter>(Node.GetMaterialExpression());
		if (Material && Source && Graph->FindNode(Source->Id) == &Node)
		{
			auto Candidate = Source->GetParameterValue().value();
			Candidate.Value = Definition.Value;
			if (Candidate == Definition) return MaterialEditing::SetParameterDefault(*Material, Definition.Id, Definition.Value);
		}
		return EditNodeExpression<DMaterialExpressionParameter>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			if (auto Applied = Draft.SetParameterDefinition(Definition); !Applied) return RejectCommand(Applied.error());
			return {};
		});
	}

	auto GraphEditInternals::SetTextureReadMode(DMaterialGraphNode& Node, EMaterialTextureReadMode Mode) -> FMaterialGraphCommandResult
	{
		return EditNodeExpression<DMaterialExpression>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			auto* Read = Draft.GetTextureSampleReadMode();
			if (!Read || Mode > EMaterialTextureReadMode::Grad) return RejectCommand("Invalid sampling mode.");
			*Read = Mode;
			return {};
		});
	}

	auto GraphEditInternals::SetStaticBool(DMaterialGraphNode& Node, FName Name, bool Value) -> FMaterialGraphCommandResult
	{
		return EditNodeExpression<DMaterialExpressionStaticBool>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			Draft.Name = Name;
			Draft.SetParameterValue(Name, {.Value = FMaterialParameterValue::MakeStaticSwitch(Value)});
			return {};
		});
	}

	auto GraphEditInternals::SetCustomData(DMaterialGraphNode& Node, uint32 Index, uint32 Count) -> FMaterialGraphCommandResult
	{
		return EditNodeExpression<DMaterialExpressionCustomData>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			Draft.ComponentCount = Count;
			if (!Draft.GetReadType() || Index > std::numeric_limits<uint32>::max() - (Count - 1))
				return RejectCommand("Invalid custom data range.");
			if (auto* Primitive = Cast<DMaterialExpressionPrimitiveCustomData>(&Draft)) Primitive->DataIndex = Index;
			else if (auto* Instance = Cast<DMaterialExpressionInstanceCustomData>(&Draft)) Instance->DataIndex = Index;
			else return RejectCommand("Unknown custom data source.");
			return {};
		});
	}

	auto GraphEditInternals::SetCollectionInput(DMaterialGraphNode& Node, DMaterialParameterCollection* Collection, FGuid ParameterId)
		-> FMaterialGraphCommandResult
	{
		if (!Collection || !Collection->FindDeclaration(ParameterId)) return RejectCommand("Choose a declared collection parameter.");
		return EditNodeExpression<DMaterialExpressionCollectionParameter>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			Draft.Collection = Collection;
			Draft.ParameterId = ParameterId;
			return {};
		});
	}

	auto GraphEditInternals::SetFunctionAsset(DMaterialGraphNode& Node, DMaterialFunctionInterface* Function) -> FMaterialGraphCommandResult
	{
		if (!Function) return RejectCommand("Choose a material function.");
		return EditNodeExpression<DMaterialExpressionFunctionCall>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			if (Cast<DMaterial>(Cast<DMaterialGraph>(Node.GetOuter())->GetMaterialOrFunction()))
			{
				const std::array<DMaterialFunctionInterface*, 1> Roots{Function};
				if (auto Valid = ValidateMaterialFunctionDependencies(Roots); !Valid)
					return RejectCommand("The function dependencies are invalid.", std::move(Valid.Diagnostics));
			}
			if (!Draft.SetMaterialFunction(Function)) return RejectCommand("Cannot assign this material function.");
			return {};
		});
	}

	auto GraphEditInternals::SetSceneInput(DMaterialGraphNode& Node, EMaterialSceneTextureId Id, bool Filtered)
		-> FMaterialGraphCommandResult
	{
		return EditNodeExpression<DMaterialExpressionSceneTexture>(Node, [&](auto& Draft) -> FMaterialGraphCommandResult {
			if (!IsValidMaterialSceneTextureRead(Id, EMaterialSceneTextureFilter::Point)) return RejectCommand("Invalid scene input.");
			Draft.SceneTextureId = Id;
			Draft.bFiltered = Filtered && IsValidMaterialSceneTextureRead(Id, EMaterialSceneTextureFilter::Linear);
			return {};
		});
	}

	auto DMaterialGraphNode::SetTextureDimension(EMaterialTextureDimension Dimension, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		const auto* Parameter = Cast<DMaterialExpressionTextureParameter>(GetMaterialExpression());
		if (!Parameter || Parameter->GetTextureSampleInfo()) return RejectCommand("Select a texture object parameter.");
		if (Dimension != EMaterialTextureDimension::Texture2D && Dimension != EMaterialTextureDimension::TextureCube)
			return RejectCommand("Unknown texture dimension.");
		if (Parameter->DefaultValue.Dimension == Dimension) return {.Status = EMaterialGraphCommandStatus::NoChange};
		return EditNodeExpression<DMaterialExpressionTextureParameter>(*this, [&](auto& Draft) -> FMaterialGraphCommandResult {
			auto& Value = Draft.DefaultValue;
			Value.Dimension = Dimension;
			Value.Texture = nullptr;
			Value.TextureReference = {};
			if (Dimension == EMaterialTextureDimension::TextureCube)
			{
				if (Draft.TextureUsage == ETextureUsage::Normal) Draft.TextureUsage = ETextureUsage::Color;
				if (Value.TextureFallback == EMaterialTextureFallback::FlatRGNormal) Value.TextureFallback = EMaterialTextureFallback::White;
			}
			return {};
		}, bShouldTransact);
	}

	auto DMaterialGraphNode::SetComponentMask(std::array<bool, 4> Channels, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Graph = Cast<DMaterialGraph>(GetOuter());
		auto* Owner = Graph ? Graph->GetMaterialOrFunction() : nullptr;
		if (!Owner) return RejectCommand("The material graph owner is no longer available.");
		auto* Mask = Cast<DMaterialExpressionComponentMask>(GetMaterialExpression());
		if (!Mask) return RejectCommand("Select a Component Mask node.");
		if (Channels == Mask->GetChannels()) return {.Status = EMaterialGraphCommandStatus::NoChange};
		return EditExpressionInputs(*Owner, bShouldTransact, "Edit Component Mask", {Mask},
			[&] { Mask->SetChannels(Channels); });
	}

	auto DMaterialGraphNode::SetAttributeOutputEnabled(FGuid AttributeId, bool Enabled, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Surface = Cast<DMaterialExpressionGetMaterialAttributes>(GetMaterialExpression());
		if (!Surface) return RejectCommand("The selected node has no material attribute outputs.");
		const auto* Definition = FMaterialAttributeDefinitionMap::Find(AttributeId);
		if (!Definition) return RejectCommand("Unknown material attribute.");
		if (Surface->IsSelected(Definition->Property) == Enabled) return {.Status = EMaterialGraphCommandStatus::NoChange};

		auto& Owner = *Surface->GetOuter();
		std::vector<DMaterialExpression*> Objects{Surface};
		std::vector<FMaterialExpressionInput*> Removed;
		FProposedLinks Links;
		auto Outputs = Surface->AttributeIDs;
		if (Enabled) Outputs.push_back(AttributeId);
		else std::erase(Outputs, AttributeId);
		if (!Enabled)
		{
			const auto UsesOutput = [&](const FMaterialExpressionInput& Input) {
				return Input.Expression.Get() == Surface && Input.OutputIndex == static_cast<int32>(Definition->Property);
			};
			// Hidden root inputs also retain authored connections.
			for (const auto& Consumer : FMaterialExpressionEditing::GetExpressions(Owner))
			{
				VisitStoredMaterialInputs(*Consumer, [&](FMaterialExpressionInput& Input) {
					if (UsesOutput(Input))
					{
						if (!std::ranges::contains(Objects, Consumer.Get())) Objects.push_back(Consumer.Get());
						Removed.push_back(&Input);
						Links.emplace(&Input, FMaterialExpressionInput{});
					}
				});
			}
		}
		return EditExpressionInputs(Owner, bShouldTransact, "Edit Material Attribute Outputs", std::move(Objects), [&] {
			Surface->AttributeIDs = std::move(Outputs);
			for (auto* Input : Removed) *Input = {};
		}, Links);
	}

	auto DMaterialGraphNode::Refresh(DMaterialExpression* Expression, size_t Ordinal) -> void
	{
		if (MaterialExpression.Get() != Expression) Pins.clear();
		MaterialExpression = Expression;
		FMaterialGraphNodeDescriptor Node{.Id = Expression->Id, .ExpressionClass = Expression->GetClass()};
		const auto* Description = FindMaterialExpressionDescription(Expression->GetClass());
		if (Cast<DMaterialExpressionFunctionOutput>(Expression) || Cast<DMaterialExpressionGetMaterialAttributes>(Expression))
			Node.ResultType = Expression->GetInputInfo(0).Type.value_or(Node.ResultType);
		else if (Description && Description->TextureSample)
		{
			// The node represents the full sample; the first visible pin exposes RGB.
			for (int32 Index = 0; const auto Output = Expression->GetOutput(Index); ++Index)
				if (Output->StoredIndex == static_cast<int32>(EMaterialSampleOutput::RGBA)) Node.ResultType = Output->Type;
		}
		else
			Node.ResultType = Expression->GetOutputValueType(0).value_or(Node.ResultType);
		if (const auto* Constant = Cast<DMaterialExpressionScalarConstant>(Expression)) Node.Data = FMaterialParameterValue::MakeScalar(Constant->Value);
		else if (const auto* Constant = Cast<DMaterialExpressionVector2Constant>(Expression)) Node.Data = FMaterialParameterValue::MakeVector2(Constant->Value);
		else if (const auto* Constant = Cast<DMaterialExpressionVector3Constant>(Expression)) Node.Data = FMaterialParameterValue::MakeVector(Constant->Value);
		else if (const auto* Constant = Cast<DMaterialExpressionVector4Constant>(Expression)) Node.Data = FMaterialParameterValue::MakeVector4(Constant->Value);
		else if (Description && Description->TextureSample)
		{
			const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression);
			Node.Data = FMaterialGraphSampleInfo{Parameter ? Parameter->Metadata.Id : FGuid{}, *Description->TextureSample};
		}
		else if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression)) Node.Data = FMaterialGraphParameterInfo{Parameter->Metadata.Id};
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression))
		{
			if (!Call->FunctionOutputs.empty()) Node.ResultType = Call->FunctionOutputs.front().ExpectedType;
		}
		auto Label = Description ? std::string(Description->Name) : std::string(Expression->GetClass()->GetDisplayName());
		View = {.Node = std::move(Node), .PrimaryLabel = std::move(Label)};
		RefreshPresentation(*Expression, Ordinal);
		SetExpressionLabels(View, Expression);
		CreatePins();
	}

	auto DMaterialGraphNode::RefreshPresentation(const DMaterialExpression& Expression, size_t Ordinal) -> void
	{
		const auto& Layout = Expression.EditorLayout;
		View.Presentation = Layout.bAuthored
			? FMaterialGraphNodePresentation{View.Node.Id, Layout.X, Layout.Y, Layout.DisplayName}
			: DefaultNodePresentation(View.Node, Ordinal);
	}

	auto DMaterialGraphNode_Root::Refresh(const DMaterial& Material, FGuid Id) -> void
	{
		const auto [X, Y] = Material.GetRootPosition();
		View = {.Node = {.Id = Id, .bMaterialOutput = true}, .PrimaryLabel = "Material Output",
			.Presentation = {Id, X, Y}};
		CreatePins();
	}

	auto DMaterialGraphNode::CreatePins() -> void
	{
		CreateInputPins();
		CreateOutputPins();

		const auto Previous = std::move(Pins);
		Pins.clear();
		Pins.reserve(View.Inputs.size() + View.Outputs.size());
		const auto AddPin = [&](EMaterialGraphPinDirection Direction, int32 Index, int32 Ordinal, FGuid Port) {
			auto Pin = FMaterialGraphPin(this, Direction, Index, Ordinal, Port);
			const auto Match = std::ranges::find_if(Previous, [&](const FMaterialGraphPin& Old) {
				return Old.Direction == Direction && Old.PortId == Port && (Port.IsValid() || Old.SourceIndex == Index);
			});
			Pin.Id = Match == Previous.end() ? FGuid::NewGuid() : Match->Id;
			Pins.push_back(std::move(Pin));
		};
		for (const auto& Input : View.Inputs)
		{
			const auto Index = Input.StoredIndex.value_or(static_cast<int32>(Input.InputIndex));
			AddPin(EMaterialGraphPinDirection::Input, Index, static_cast<int32>(&Input - View.Inputs.data()), Input.PortId);
		}
		for (const auto& Output : View.Outputs)
			AddPin(EMaterialGraphPinDirection::Output, Output.SourceIndex, static_cast<int32>(&Output - View.Outputs.data()), Output.PortId);
	}

	auto DMaterialGraphNode::GetInputPin(int32 Index) const -> const FMaterialGraphPin*
	{
		return Index >= 0 && static_cast<size_t>(Index) < View.Inputs.size() ? &Pins[Index] : nullptr;
	}

	auto DMaterialGraphNode::GetOutputPin(int32 Index) const -> const FMaterialGraphPin*
	{
		return Index >= 0 && static_cast<size_t>(Index) < View.Outputs.size() ? &Pins[View.Inputs.size() + Index] : nullptr;
	}

	auto DMaterialGraphNode::FindInputPin(uint32 Index) const -> const FMaterialGraphPin*
	{
		const auto It = std::ranges::find_if(View.Inputs, [&](const auto& Pin) { return !Pin.MaterialProperty && !Pin.PortId.IsValid() && Pin.InputIndex == Index; });
		return GetInputPin(static_cast<int32>(It - View.Inputs.begin()));
	}

	auto DMaterialGraphNode::FindInputPin(FGuid Port) const -> const FMaterialGraphPin*
	{
		if (!Port.IsValid()) return nullptr;
		const auto It = std::ranges::find(View.Inputs, Port, &FMaterialGraphPinView::PortId);
		return GetInputPin(static_cast<int32>(It - View.Inputs.begin()));
	}

	auto DMaterialGraphNode::FindInputPin(EMaterialProperty Property) const -> const FMaterialGraphPin*
	{
		const auto It = std::ranges::find(View.Inputs, std::optional{Property}, &FMaterialGraphPinView::MaterialProperty);
		return GetInputPin(static_cast<int32>(It - View.Inputs.begin()));
	}

	auto DMaterialGraphNode::FindPinById(FGuid PinId) const -> const FMaterialGraphPin*
	{
		const auto It = std::ranges::find(Pins, PinId, &FMaterialGraphPin::Id);
		return It == Pins.end() ? nullptr : &*It;
	}

	auto DMaterialGraphNode::AllocateDefaultPins() -> void
	{
		auto* Graph = Cast<DMaterialGraph>(GetOuter());
		if (!Graph || Graph->FindNode(View.Node.Id) != this) return;
		Graph->RefreshNodes();
	}

	auto DMaterialGraphNode_Root::CreateInputPins() -> void
	{
		const auto* Material = Cast<DMaterial>(Cast<DMaterialGraph>(GetOuter())->GetMaterialOrFunction());
		if (!Material) return;
		const auto Properties = GetMaterialDomainInputProperties(EMaterialDomain::Surface);
		const auto Active = FMaterialAttributeDefinitionMap::GetActiveProperties(Material->GetDomain(), Material->GetStaticProperties());
		const bool bPacked = Material->UsesMaterialAttributes();
		for (uint32 Index = 0; Index < Properties.size(); ++Index)
		{
			const auto Property = Properties[Index];
			const bool bAttributes = Property == EMaterialProperty::MP_MaterialAttributes;
			const auto Description = Material->GetExpressionInputDescription(Property);
			check(Description);
			FMaterialGraphPinView Pin{.InputIndex = Index, .MaterialProperty = Property, .Name = std::string(Description->Name),
				.AcceptedTypes = FMaterialExpressionInputInfo{.Type = Description->Type,
					.bAllowImplicitCast = MaterialAttributeAllowsImplicitCast(Property)}.GetAcceptedValueTypes()};
			if (Property == EMaterialProperty::MP_WorldPositionOffset)
				Pin.Constraint.Stages = EMaterialEvaluationStage::Vertex;
			else if (!bAttributes)
			{
				const auto Semantics = GetMaterialSurfaceOutputSemantics(Property);
				Pin.Constraint.Stages = Semantics.Stages;
			}
			if (const auto& Numeric = Description->Numeric)
			{
				Pin.InlineDefault = DefaultView(ReadMaterialNumericDefault(*Numeric, Property));
				if (SupportsMaterialRootConstant(Property))
				{
					Pin.bSupportsConstant = true;
					Pin.bUseConstant = Numeric->UseConstant;
					Pin.RetainedConstant = DefaultView(Numeric->Constant);
				}
			}
			Pin.bActive = bPacked ? bAttributes : std::ranges::contains(Active, Property);
			View.Inputs.push_back(std::move(Pin));
		}
	}

	auto DMaterialGraphNode::CreateInputPins() -> void
	{
		auto* Expression = MaterialExpression.Get();
		const auto& Node = View.Node;
		const auto AppendInput = [&](uint32 InputIndex, const FMaterialExpressionInputInfo& Info, const FMaterialExpressionInput* Input) {
			const auto Index = static_cast<int32>(InputIndex);
			// Stale attribute selectors remain in storage for traversal but have no graph pin.
			if (Node.ExpressionClass == DMaterialExpressionSetMaterialAttributes::StaticClass() && !Info.Type) return;
			const auto Name = Info.Name.empty() && Node.ExpressionClass != DMaterialExpressionFunctionOutput::StaticClass()
				? std::string_view{"Value"} : Info.Name;
			FMaterialGraphPinView Pin{.InputIndex = InputIndex,
				.Name = std::string(Name)};
			Pin.bActive = Info.bActive;
			Pin.StoredIndex = Info.StoredIndex;
			Pin.AcceptedTypes = Info.GetAcceptedValueTypes();
			if (Info.AcceptedTypes && !Info.Type)
			{
				// Prefer the connected width for styling while retaining all valid reconnection types.
				const auto Preferred = std::ranges::find(Pin.AcceptedTypes, Node.ResultType);
				if (Preferred != Pin.AcceptedTypes.end()) std::rotate(Pin.AcceptedTypes.begin(), Preferred, Preferred + 1);
			}
			if (const auto* Port = Info.FunctionPort)
			{
				Pin.PortId = Port->Id;
				Pin.SourceType = Port->Type;
				Pin.Default = Port->Default;
				Pin.Constraint = Port->Constraint;
				Pin.bAdvanced = Port->bAdvanced;
			}
			else if (const auto Numeric = Expression->GetNumericInputDefault(Index))
			{
				Pin.bUseConstant = Numeric->UseConstant;
				Pin.bSupportsConstant = Input && Expression->FindNumericInput(*Input);
				Pin.RetainedConstant = DefaultView(Numeric->Constant);
				if (Numeric->UseConstant)
					Pin.InlineDefault = Pin.RetainedConstant;
				else
					Pin.InlineDefault = DefaultView(GetMaterialExpressionInputFallback(*Expression, Index));
			}
			if (Input && !Input->IsConnected() && !Info.FunctionPort)
			{
				if (Pin.InlineDefault.Kind != EMaterialInputDefaultKind::None) Pin.SourceType = Pin.InlineDefault.Type;
				else if (!Pin.AcceptedTypes.empty()) Pin.SourceType = Pin.AcceptedTypes.front();
			}
			View.Inputs.push_back(std::move(Pin));
		};
		if (Node.ExpressionClass == DMaterialExpressionFunctionCall::StaticClass())
		{
			std::vector<FMaterialExpressionInputInfo> Inputs;
			for (int32 Ordinal = 0; ; ++Ordinal)
			{
				const auto Info = Expression->GetInputInfo(Ordinal);
				if (!Info.FunctionPort) break;
				Inputs.push_back(Info);
			}
			std::ranges::stable_sort(Inputs, {}, [](const auto& Info) { return Info.FunctionPort->DisplayOrder; });
			for (const auto& Info : Inputs) AppendInput(static_cast<uint32>(View.Inputs.size()), Info, nullptr);
		}
		else
			VisitMaterialExpressionInputs(*Expression, [&](uint32 Index, FMaterialExpressionInput& Input) {
				AppendInput(Index, Expression->GetInputInfo(static_cast<int32>(Index)), &Input);
			});
	}

	auto DMaterialGraphNode::CreateOutputPins() -> void
	{
		auto* Expression = MaterialExpression.Get();
		const auto& Node = View.Node;
		const auto AppendOutput = [&](const GraphEditInternals::FExpressionOutputPin& Pin) {
			const auto& Output = Pin.Output;
			const auto OutputIndex = Output.PortId.IsValid() ? uint8{0} : static_cast<uint8>(Pin.SourceIndex);
			View.Outputs.push_back({.SourceIndex = Pin.SourceIndex, .OutputIndex = OutputIndex, .PortId = Output.PortId,
				.Name = Output.Name.empty() && Node.ExpressionClass != DMaterialExpressionFunctionInput::StaticClass()
					? GetProgramTypeName(Output.Type) : std::string(Output.Name), .Type = Output.Type,
				.Constraint = Output.FunctionPort ? Output.FunctionPort->Constraint : FMaterialFunctionValueConstraint{}});
		};
		std::vector<GraphEditInternals::FExpressionOutputPin> Ordered;
		for (int32 Ordinal = 0; const auto Pin = GraphEditInternals::GetExpressionOutputPin(*Expression, Ordinal); ++Ordinal)
		{
			if (Pin->Output.FunctionPort) Ordered.push_back(*Pin);
			else AppendOutput(*Pin);
		}
		std::ranges::stable_sort(Ordered, {}, [](const auto& Pin) { return Pin.Output.FunctionPort->DisplayOrder; });
		for (const auto& Pin : Ordered) AppendOutput(Pin);
	}

}
