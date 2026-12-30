#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Graph/MaterialGraphExpressionRegistry.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "MaterialGraph.h"
#include "Graph/MaterialEditingOperations.h"
#include "MaterialExpressionParameters.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "DObject/ObjectLifecycle.h"
#include "MaterialGraphValueTypes.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "DObject/Class.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/Material.h"
#include "MaterialGraphEditInternals.h"
#include "MaterialGraphCommands.h"
#include "Materials/MaterialExpressionInputs.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;


	namespace
	{

		auto UsesVectorConstantNodes(const DMaterialExpression* Expression) -> bool
		{
			return Cast<DMaterialExpressionNegate>(Expression) || Cast<DMaterialExpressionVertexInterpolator>(Expression)
				|| Cast<DMaterialExpressionReflect>(Expression) || Cast<DMaterialExpressionStaticSwitch>(Expression)
				|| Cast<DMaterialExpressionQualitySwitch>(Expression) || Cast<DMaterialExpressionFeatureLevelSwitch>(Expression);
		}

		struct FEditableInput
		{
			FMaterialExpressionInput* Source = nullptr;
			std::optional<EMaterialProperty> RootProperty;
			std::string Message;
			FMaterialNumericInput* Numeric = nullptr;
			std::vector<float> Inherited;
			float* Scalar = nullptr;

			auto SupportsDefault() const -> bool { return Scalar || (Numeric && (!RootProperty || SupportsMaterialRootConstant(*RootProperty))); }
			auto Read() const -> std::vector<float>
			{
				if (Scalar) return {*Scalar};
				if (RootProperty) return ReadMaterialNumericDefault(*Numeric, *RootProperty);
				return Numeric && Numeric->UseConstant ? Numeric->Constant : Inherited;
			}
			auto WriteRootConstant(const std::vector<float>& Value) const -> bool
			{
				if (!Value.empty() && Value.size() != Numeric->Constant.size()) return false;
				if (Value.empty()) Numeric->UseConstant = false;
				else Numeric->SetConstant(Value);
				return true;
			}
		};

		auto IsExpressionMember(DObject& Owner, const DMaterialExpression* Expression) -> bool
		{
			return Expression && std::ranges::contains(FMaterialExpressionEditing::GetExpressions(Owner), Expression,
				[](const auto& Member) { return Member.Get(); });
		}

		auto FindRootInput(FMaterialRootInputs& Root, EMaterialProperty Property) -> FEditableInput
		{
			if (Property == EMaterialProperty::MP_MaterialAttributes) return {.Source = &Root.Attributes};
			auto* Numeric = Root.Properties.Find(Property);
			if (!Numeric) return {.Message = "The material property is unavailable."};
			return {.Source = &Numeric->Connection, .RootProperty = Property, .Numeric = Numeric};
		}

		auto FindInput(DMaterialExpression* Expression, FExpressionInputKey Key) -> FEditableInput
		{
			if (!Expression) return {.Message = "The input owner is unavailable."};
			if (const auto* PortId = std::get_if<FGuid>(&Key))
			{
				auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression);
				if (!Call || !Call->Function.IsValid()) return {.Message = "The function input owner is unavailable."};
				const auto Index = Call->FindInputBindingIndex(*PortId);
				if (Index < 0) return {.Message = "The function input has no binding."};
				return {.Source = &Call->FunctionInputs[Index].Input};
			}
			const auto Index = std::get<uint32>(Key);
			if (Cast<DMaterialExpressionFunctionCall>(Expression)) return {.Message = "A function input requires a port identity."};
			FEditableInput Result;
			if (std::in_range<int32>(Index)) Result.Source = Expression->GetInput(static_cast<int32>(Index));
			if (!Result.Source) return {.Message = "The expression input is unavailable."};
			Result.Scalar = Expression->GetScalarInputDefault(static_cast<int32>(Index));
			if (Result.Scalar) return Result;
			Result.Numeric = Expression->FindNumericInput(*Result.Source);
			if (Result.Numeric) Result.Inherited = GetMaterialExpressionInputFallback(*Expression, static_cast<int32>(Index));
			return Result;
		}

		auto CommitInputLink(DObject& Owner, bool bShouldTransact, std::string Description,
			FMaterialExpressionCollection& Candidate, FMaterialRootInputs* Root,
			FMaterialExpressionInput& Slot, FMaterialExpressionInput Next) -> FMaterialGraphCommandResult
		{
			if (Root)
			{
				Slot = Next;
				return CommitGraphEdit(Owner, bShouldTransact, std::move(Description), Candidate, Root);
			}
			return CommitGraphEdit(Owner, bShouldTransact, std::move(Description), Candidate, nullptr, {{&Slot, Next}});
		}

		auto MakeConstant(std::span<const float> Value) -> TStrongObjectPtr<DMaterialExpression>
		{
			TStrongObjectPtr<DMaterialExpression> Result;
			if (Value.size() == 1) { auto* E = NewObject<DMaterialExpressionScalarConstant>(); E->Value = Value[0]; Result.Reset(E); }
			if (Value.size() == 2) { auto* E = NewObject<DMaterialExpressionVector2Constant>(); E->Value = FVector2(Value[0], Value[1]); Result.Reset(E); }
			if (Value.size() == 3)
			{
				auto* E = NewObject<DMaterialExpressionVector3Constant>();
				E->Value = FVector3(Value[0], Value[1], Value[2]);
				Result.Reset(E);
			}
			if (Value.size() == 4) { auto* E = NewObject<DMaterialExpressionVector4Constant>(); E->Value = FVector4(Value[0], Value[1], Value[2], Value[3]); Result.Reset(E); }
			if (Result) Result->Id = FGuid::NewGuid();
			return Result;
		}

		auto CanBroadcastScalar(std::span<const float> Components) -> bool
		{
			return std::ranges::all_of(Components, [&](float Value) {
				return std::bit_cast<uint32>(Value) == std::bit_cast<uint32>(Components.front());
			});
		}

		auto ReadConstant(const DMaterialExpression* Source) -> std::vector<float>
		{
			if (const auto* E = Cast<DMaterialExpressionScalarConstant>(Source)) return {E->Value};
			if (const auto* E = Cast<DMaterialExpressionVector2Constant>(Source)) return {static_cast<float>(E->Value.x), static_cast<float>(E->Value.y)};
			if (const auto* E = Cast<DMaterialExpressionVector3Constant>(Source)) return {static_cast<float>(E->Value.x), static_cast<float>(E->Value.y), static_cast<float>(E->Value.z)};
			if (const auto* E = Cast<DMaterialExpressionVector4Constant>(Source)) return {static_cast<float>(E->Value.x), static_cast<float>(E->Value.y), static_cast<float>(E->Value.z), static_cast<float>(E->Value.w)};
			return {};
		}
	}

	auto GraphEditInternals::GetExpressionInputKey(const FMaterialGraphPinView& Input) -> FExpressionInputKey
	{
		if (Input.PortId.IsValid()) return Input.PortId;
		return Input.InputIndex;
	}

	namespace
	{
		auto SetConstant(DObject* Owner, DMaterialExpression* Expression, uint32 Index, std::optional<EMaterialProperty> Property,
			bool Enabled, bool bShouldTransact) -> FMaterialGraphCommandResult
		{
			if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
			if (!Owner) return RejectCommand("The material graph owner is no longer available.");
			if (!Property && !IsExpressionMember(*Owner, Expression)) return RejectCommand("The input owner is unavailable.");
			std::optional<FMaterialRootInputs> RootEdit;
			if (Property) RootEdit = Cast<DMaterial>(Owner)->CaptureRootInputs();
			const auto Input = RootEdit ? FindRootInput(*RootEdit, *Property) : FindInput(Expression, Index);
			if (!Input.Message.empty()) return RejectCommand(Input.Message);
			if (!Input.Numeric || !Input.SupportsDefault()) return RejectCommand("This input does not support an editable constant.");
			if (Input.Numeric->UseConstant == Enabled) return {.Status = EMaterialGraphCommandStatus::NoChange};
			if (RootEdit)
			{
				Input.Numeric->UseConstant = Enabled;
				auto& Material = *Cast<DMaterial>(Owner);
				if (auto Valid = ValidateProposedGraph(Material, Material.GetExpressionCollection(), {}, &*RootEdit, nullptr); !Valid)
					return Valid;
				const std::array<DObject*, 1> Objects{Material.GetEditorOnlyData()};
				return RecordGraphEdit(Material, bShouldTransact, "Set Material Input Constant", Objects, [&] {
					require(FMaterialExpressionEditing::SetRootInputs(Material, std::move(*RootEdit)));
				});
			}
			auto Next = *Input.Numeric;
			Next.UseConstant = Enabled;
			return EditExpressionInputs(*Owner, bShouldTransact, Enabled ? "Enable Input Constant" : "Use Definition Default", {Expression},
				[&] { *Input.Numeric = std::move(Next); });
		}

		auto WriteDefault(DObject* Owner, DMaterialExpression* Expression, FExpressionInputKey Key, std::optional<EMaterialProperty> Property,
			FMaterialInputDefault Value, bool bShouldTransact) -> FMaterialGraphCommandResult
		{
			if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
			if (!Owner) return RejectCommand("The material graph owner is no longer available.");
			if (!Property && !IsExpressionMember(*Owner, Expression)) return RejectCommand("The input owner is unavailable.");
			std::optional<FMaterialRootInputs> Root;
			if (Property) Root = Cast<DMaterial>(Owner)->CaptureRootInputs();
			const auto Input = Root ? FindRootInput(*Root, *Property) : FindInput(Expression, Key);
			if (!Input.Message.empty()) return RejectCommand(Input.Message);
			if (!Input.SupportsDefault()) return RejectCommand("This input does not support an inline numeric value.");
			std::vector<float> Components;
			if (Value.Kind == EMaterialInputDefaultKind::Literal && Value.Type <= EMaterialProgramValueType::Float4)
			{
				const std::array Values{Value.Literal.X, Value.Literal.Y, Value.Literal.Z, Value.Literal.W};
				Components.assign(Values.begin(), Values.begin() + static_cast<uint32>(Value.Type) + 1);
			}
			else if (Value.Kind != EMaterialInputDefaultKind::None) return RejectCommand("The input default is not numeric.");
			if (Components.size() > 1 && (Input.Scalar || UsesVectorConstantNodes(Expression)))
			{
				if (Input.Scalar && CanBroadcastScalar(Components)) Components.resize(1);
				else
				{
					if (Input.Source->IsConnected()) return RejectCommand("Disconnect this input before assigning a vector constant.");
					auto Constant = MakeConstant(Components);
					SetNodeLayout(*Constant, Expression->EditorLayout.X - 320, Expression->EditorLayout.Y);
					FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner)};
					Candidate.Expressions.emplace_back(Constant.Get());
					return CommitGraphEdit(*Owner, bShouldTransact, "Set Vector Constant", Candidate, nullptr, {{Input.Source, {Constant.Get()}}});
				}
			}
			if (Input.Scalar)
			{
				const auto* Defaults = Cast<DMaterialExpression>(Expression->GetClass()->GetDefaultObject());
				const float Next = Components.empty() ? *Defaults->GetScalarInputDefault(std::get<uint32>(Key)) : Components.front();
				if (std::bit_cast<uint32>(*Input.Scalar) == std::bit_cast<uint32>(Next)) return {.Status = EMaterialGraphCommandStatus::NoChange};
				return EditExpressionInputs(*Owner, bShouldTransact, "Edit Input Default", {Expression}, [&] { *Input.Scalar = Next; });
			}
			if (Input.Numeric->UseConstant == !Components.empty() && (Components.empty() || Input.Numeric->Constant == Components))
				return {.Status = EMaterialGraphCommandStatus::NoChange};
			if (Root)
			{
				if (!Input.WriteRootConstant(Components)) return RejectCommand("The input default has an incompatible width.");
				auto& Material = *Cast<DMaterial>(Owner);
				if (auto Valid = ValidateProposedGraph(Material, Material.GetExpressionCollection(), {}, &*Root, nullptr); !Valid)
					return Valid;
				const std::array<DObject*, 1> Objects{Material.GetEditorOnlyData()};
				return RecordGraphEdit(Material, bShouldTransact, "Edit Input Default", Objects, [&] {
					require(FMaterialExpressionEditing::SetRootInputs(Material, std::move(*Root)));
				});
			}
			auto Next = *Input.Numeric;
			if (Components.empty()) Next.UseConstant = false;
			else Next.SetConstant(Components);
			return EditExpressionInputs(*Owner, bShouldTransact, "Edit Input Default", {Expression},
				[&] { *Input.Numeric = std::move(Next); });
		}

	}

	auto GraphEditInternals::WriteInputDefault(DObject* Owner, DMaterialExpression* Expression, FExpressionInputKey Input,
		FMaterialInputDefault Value, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		return WriteDefault(Owner, Expression, Input, {}, std::move(Value), bShouldTransact);
	}

	auto GraphEditInternals::WriteInputDefault(DMaterial* Material, EMaterialProperty Property,
		FMaterialInputDefault Value, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		return WriteDefault(Material, nullptr, uint32{0}, Property, std::move(Value), bShouldTransact);
	}

	auto GraphEditInternals::SetInputConstantEnabled(DObject* Owner, DMaterialExpression* Expression, uint32 Index,
		bool Enabled, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		return SetConstant(Owner, Expression, Index, {}, Enabled, bShouldTransact);
	}

	auto GraphEditInternals::SetInputConstantEnabled(DMaterial* Material, EMaterialProperty Property,
		bool Enabled, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		return SetConstant(Material, nullptr, 0, Property, Enabled, bShouldTransact);
	}

	namespace
	{
		auto FindEditableInput(DObject& Owner, DMaterialExpression* Expression, const FMaterialGraphPinView& View,
			std::optional<FMaterialRootInputs>& Root) -> FEditableInput
		{
			if (auto* Material = Cast<DMaterial>(&Owner); Material && View.MaterialProperty)
			{
				Root = Material->CaptureRootInputs();
				return FindRootInput(*Root, *View.MaterialProperty);
			}
			return FindInput(Expression, GetExpressionInputKey(View));
		}

		auto ExtractValue(const FEditableInput& Input, const FMaterialGraphPinView& InputView) -> std::vector<float>
		{
			if (!Input.Source || Input.Source->IsConnected()) return {};
			auto Value = Input.Read();
			if (InputView.PortId.IsValid() && InputView.SourceType <= EMaterialProgramValueType::Float4)
			{
				const auto V = InputView.Default.Kind == EMaterialFunctionDefaultKind::Numeric ? InputView.Default.Numeric : FMaterialProgramLiteral{};
				const std::array Components{V.X, V.Y, V.Z, V.W};
				Value.assign(Components.begin(), Components.begin() + static_cast<size_t>(InputView.SourceType) + 1);
			}
			return Value;
		}

		auto InlineValue(const FEditableInput& Input, DMaterialExpression* Expression, uint32 InputIndex)
			-> std::expected<std::vector<float>, std::string>
		{
			if (!Input.Source || !Input.SupportsDefault() || Input.Source->OutputIndex != 0)
				return std::unexpected("This source cannot be represented by an inline binding.");
			auto* Source = Input.Source->Expression.Get();
			auto Value = ReadConstant(Source);
			if (Value.empty()) return std::unexpected("Only numeric constants can be inlined; parameter exposure remains an explicit node.");
			if (Input.RootProperty && Value.size() != Input.Numeric->Constant.size())
				return std::unexpected("The constant has an incompatible width.");
			if (Value.size() > 1 && UsesVectorConstantNodes(Expression))
				return std::unexpected("Keep the vector constant connected to this input.");
			if (Input.Scalar && Value.size() > 1)
			{
				if (!CanBroadcastScalar(Value)) return std::unexpected("This input needs a vector constant node for distinct components.");
				const bool UsesOperandWidth = Cast<DMaterialExpressionOperandArithmetic>(Expression) != nullptr;
				bool HasOtherOperand = false;
				bool PreservesWidth = false;
				for (uint32 Slot = 0; Slot < Expression->GetAuthoredInputCount(); ++Slot)
				{
					if (Slot == InputIndex || !Expression->GetInputInfo(Slot).bActive) continue;
					const auto* Other = Expression->GetInput(Slot);
					if (!Other || !Other->IsConnected()) continue;
					HasOtherOperand = true;
					const auto Pin = FindExpressionOutputPin(*Other->Expression, Other->OutputIndex);
					if (Pin && (Pin->Output.Type == static_cast<EMaterialProgramValueType>(Value.size() - 1)
						|| (UsesOperandWidth && Pin->Output.Type <= EMaterialProgramValueType::Float4 && size_t(Pin->Output.Type) + 1 >= Value.size()))) PreservesWidth = true;
				}
				if ((UsesOperandWidth || HasOtherOperand) && !PreservesWidth) return std::unexpected("Keep the vector constant connected to preserve the result width.");
				Value.resize(1);
			}
			return Value;
		}

		template<class TParameter, class TSample>
		auto ConvertSample(DMaterialGraph& Graph, const TSample& Sample) -> FMaterialGraphCommandResult
		{
			if (Sample.Texture.IsConnected()) return RejectCommand("Disconnect the texture resource before converting the sample.");
			TStrongObjectPtr<TParameter> Parameter(NewObject<TParameter>());
			InitializeParameter(*Parameter, *Graph.GetMaterialOrFunction(), "TextureParameter");
			Parameter->Id = Sample.Id;
			Parameter->ReadMode = Sample.ReadMode;
			Parameter->MipValue = Sample.MipValue;
			Parameter->DDX = Sample.DDX;
			Parameter->DDY = Sample.DDY;
			if constexpr (std::is_same_v<TSample, DMaterialExpressionTextureSample2D>) Parameter->UV = Sample.UV;
			else Parameter->Direction = Sample.Direction;
			return Graph.ReplaceExpression(*Parameter);
		}

		auto PromotionError(const DMaterialGraph& Graph, const FMaterialGraphPin* Pin) -> std::string_view
		{
			auto* Material = Cast<DMaterial>(Graph.GetMaterialOrFunction());
			if (!Graph.GetMaterialOrFunction()) return "The graph owner is unavailable.";
			auto* Node = Pin ? Pin->GetOwningNode() : nullptr;
			if (!Node || Graph.FindNode(Node->GetView().Node.Id) != Node || Pin->Direction != EMaterialGraphPinDirection::Input
				|| Node->GetInputPin(Pin->DisplayIndex) != Pin || !Pin->LinkedTo.empty())
				return "Select an unconnected input.";
			const auto& View = Node->GetView();
			const auto& Input = View.Inputs[Pin->DisplayIndex];
			if (Input.MaterialProperty)
			{
				if (!Material) return "Only materials have root inputs.";
				const auto Root = Material->GetNumericInputForProperty(*Input.MaterialProperty);
				if (!Root || Root->Connection.IsConnected() || *Input.MaterialProperty == EMaterialProperty::MP_Normal)
					return "This root input cannot be promoted to a numeric parameter.";
			}
			if (Input.SourceType > EMaterialProgramValueType::Float4)
				return "Only numeric inputs can be promoted.";
			if (Input.PortId.IsValid() && Pin->SourceIndex < 0)
				return "The function input has no binding.";
			if (Input.Default.IsSet() && Input.Default.Kind != EMaterialFunctionDefaultKind::Numeric)
				return "Only numeric function defaults can be promoted.";
			if (View.Node.ExpressionClass == DMaterialExpressionSetMaterialAttributes::StaticClass() && Input.InputIndex != 0)
				return "An unconnected attribute inherits its value from the incoming surface.";
			if (View.Node.UsesMeshUV(Input))
				return "Enable a constant before promoting an inherited input.";
			return {};
		}
	}

	auto FMaterialGraphSchema::GetContextMenuActions(const DMaterialGraph& Graph,
		const DMaterialGraphNode* Selected, const FMaterialGraphPin* Pin) const -> std::vector<FMaterialGraphContextAction>
	{
		std::vector<FMaterialGraphContextAction> Actions;
		if (Pin)
		{
			if (!Pin->LinkedTo.empty())
				Actions.push_back({"Break links", [](DMaterialGraph& Current, auto* Live) {
					return Current.GetSchema().BreakPinLinks(Live);
				}});
			if (Pin->Direction != EMaterialGraphPinDirection::Input) return Actions;
			if (PromotionError(Graph, Pin).empty())
				Actions.push_back({"Promote to parameter", [](DMaterialGraph& Current, auto* Live) {
					return Current.PromoteInputToParameter(Live);
				}});

			const auto& Input = Pin->GetOwningNode()->GetView().Inputs[Pin->DisplayIndex];
			auto* Asset = Graph.GetMaterialOrFunction();
			if (Asset && Input.bActive && (!Input.MaterialProperty || SupportsMaterialRootConstant(*Input.MaterialProperty)))
			{
				auto* Expression = Pin->GetOwningNode()->GetMaterialExpression();
				std::optional<FMaterialRootInputs> Root;
				const auto Binding = FindEditableInput(*Asset, Expression, Input, Root);
				if (!Pin->LinkedTo.empty() && InlineValue(Binding, Expression, Input.InputIndex))
					Actions.push_back({"Inline constant", [](DMaterialGraph&, auto* Live) {
						return Live ? Live->GetOwningNode()->InlineInputNode(Live) : RejectCommand("The input is unavailable.");
					}});
				if (!ExtractValue(Binding, Input).empty())
					Actions.push_back({Input.PortId.IsValid() ? "Connect constant" : "Extract constant", [](DMaterialGraph&, auto* Live) {
						return Live && Live->GetOwningNode()->ExtractInputDefault(Live) ? FMaterialGraphCommandResult{}
							: RejectCommand("Cannot extract a constant from this input.");
					}});
			}
			if (!Input.MaterialProperty) return Actions;
			auto* Material = Cast<DMaterial>(Graph.GetMaterialOrFunction());
			if (Material && MaterialEditing::SurfaceTextureOutput(*Material, *Input.MaterialProperty))
				Actions.push_back({"Add texture", [Property = *Input.MaterialProperty](DMaterialGraph& Current, auto* Live) {
					auto* Owner = Cast<DMaterial>(Current.GetMaterialOrFunction());
					if (!Owner || !Live) return RejectCommand("The material input is unavailable.");
					const auto& Root = Live->GetOwningNode()->GetView().Presentation;
					return MaterialEditing::AddTextureToSurfaceOutput(*Owner, {Property, Root.X - 320, Root.Y});
				}});
			if (Input.bUseConstant)
				Actions.push_back({"Reset default", [](DMaterialGraph&, auto* Live) {
					return Live ? Live->GetOwningNode()->SetPinUseConstant(Live, false) : RejectCommand("The input is unavailable.");
				}});
			return Actions;
		}

		if (!Selected) return Actions;
		const auto& Node = Selected->GetView().Node;
		const auto* Expression = Selected->GetMaterialExpression();
		if (Cast<DMaterialExpressionTextureSample2D>(Expression) || Cast<DMaterialExpressionTextureSampleCube>(Expression))
			Actions.push_back({"Convert to parameter", [Id = Node.Id](DMaterialGraph& Current, auto*) {
				const auto* Target = Current.FindNode(Id);
				const auto* Live = Target ? Target->GetMaterialExpression() : nullptr;
				if (const auto* Sample = Cast<DMaterialExpressionTextureSample2D>(Live))
					return ConvertSample<DMaterialExpressionTextureSampleParameter2D>(Current, *Sample);
				if (const auto* Cube = Cast<DMaterialExpressionTextureSampleCube>(Live))
					return ConvertSample<DMaterialExpressionTextureSampleParameterCube>(Current, *Cube);
				return RejectCommand("The texture sample is unavailable.");
			}});
		if (!Node.IsConstant()) return Actions;
		for (auto Type : {EMaterialProgramValueType::Float, EMaterialProgramValueType::Float2,
			EMaterialProgramValueType::Float3, EMaterialProgramValueType::Float4})
			if (Node.ResultType != Type)
				Actions.push_back({std::string("Change to ") + GetProgramTypeName(Type), [Id = Node.Id, Type](DMaterialGraph& Current, auto*) {
					auto* Target = Current.FindNode(Id);
					if (!Target || !Target->GetView().Node.IsConstant()) return RejectCommand("The constant is unavailable.");
					return Target->SetConstantValue(MakeParameterValue(Type, Target->GetView().Node.GetConstantLiteral()));
				}});
		Actions.push_back({"Convert to parameter", [Id = Node.Id](DMaterialGraph& Current, auto*) {
			auto* Owner = Current.GetMaterialOrFunction();
			if (!Owner) return RejectCommand("The graph owner is unavailable.");
			return MaterialEditing::ConvertConstantToParameter(*Owner, Id, UniqueParameterName(*Owner, "Parameter"));
		}});
		return Actions;
	}

	auto DMaterialGraph::PromoteInputToParameter(const FMaterialGraphPin* Pin, bool bShouldTransact)
		-> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		if (const auto Error = PromotionError(*this, Pin); !Error.empty()) return RejectCommand(std::string(Error));
		auto& GraphOwner = *GetMaterialOrFunction();
		auto* Node = Pin->GetOwningNode();
		const auto& View = Node->GetView();
		const auto& Input = View.Inputs[Pin->DisplayIndex];
		auto Literal = Input.Default.IsSet() ? Input.Default.Numeric : Input.InlineDefault.Literal;
		const auto Type = Input.InlineDefault.Kind == EMaterialInputDefaultKind::Literal ? Input.InlineDefault.Type : Input.SourceType;
		if (View.Node.ExpressionClass == DMaterialExpressionMakeMaterialAttributes::StaticClass())
			Literal = FMaterialAttributeDefinitionMap::GetDefinitions()[Input.InputIndex].DefaultValue;

		FMaterialParameterDefinition Definition;
		Definition.Id = FGuid::NewGuid();
		const auto BaseName = Input.Name.empty() ? std::string("Parameter") : Input.Name;
		Definition.Name = UniqueParameterName(GraphOwner, BaseName);
		Definition.DisplayName = Definition.Name.ToString();
		Definition.Value = MakeParameterValue(Type, Literal);
		Definition.Type = Definition.Value.GetType();
		auto Created = MakeParameterExpression(Definition);
		if (!Created) return RejectCommand(std::move(Created.Message));
		auto& Parameter = *Created.Expression;
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(GraphOwner)};
		std::optional<FMaterialRootInputs> Root;
		auto Destination = FindEditableInput(GraphOwner, Node->GetMaterialExpression(), Input, Root);
		if (!Destination.Source) return RejectCommand(std::move(Destination.Message));
		if (Destination.Source->IsConnected()) return RejectCommand("The input is already connected.");
		const bool NeedsMask = Type == EMaterialProgramValueType::Float2;
		const auto X = View.Presentation.X - 320;
		const auto Y = View.Presentation.Y;
		Candidate.Expressions.emplace_back(&Parameter);
		SetNodeLayout(Parameter, NeedsMask ? X - 320 : X, Y);
		FMaterialExpressionInput Next{&Parameter, GetPromotedParameterOutput(Type)};
		TStrongObjectPtr<DMaterialExpression> Mask;
		if (NeedsMask)
		{
			Mask = MakeParameterRGMask(Parameter);
			Next = {Mask.Get()};
			Candidate.Expressions.emplace_back(Mask.Get());
			SetNodeLayout(*Mask, X, Y);
		}
		return CommitInputLink(GraphOwner, bShouldTransact, "Promote Input Parameter", Candidate, Root ? &*Root : nullptr,
			*Destination.Source, Next);
	}

	auto DMaterialGraphNode::ExtractInputDefault(const FMaterialGraphPin* Pin, bool bShouldTransact) -> DMaterialGraphNode*
	{
		if (!CanApplyEditorEdit()) return nullptr;
		auto* Graph = ResolveInputGraph(Pin);
		auto* Expression = GetMaterialExpression();
		if (!Graph) return nullptr;
		const auto& InputView = View.Inputs[Pin->DisplayIndex];
		auto& Owner = *Graph->GetMaterialOrFunction();
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(Owner)};
		std::optional<FMaterialRootInputs> Root;
		const auto Input = FindEditableInput(Owner, Expression, InputView, Root);
		if (!Input.Message.empty()) return nullptr;
		const auto Value = ExtractValue(Input, InputView);
		if (Value.empty()) return nullptr;
		auto Constant = MakeConstant(Value);
		if (!Constant) return nullptr;
		SetNodeLayout(*Constant, View.Presentation.X - 320, View.Presentation.Y);
		const auto Id = Constant->Id;
		Candidate.Expressions.emplace_back(Constant.Get());
		auto Result = CommitInputLink(Owner, bShouldTransact, "Extract Input Node", Candidate, Root ? &*Root : nullptr,
			*Input.Source, {Constant.Get()});
		if (!Result) return nullptr;
		return Graph->GetCreatedNode(Id);
	}

	auto DMaterialGraphNode::InlineInputNode(const FMaterialGraphPin* Pin, bool bShouldTransact) -> FMaterialGraphCommandResult
	{
		if (!CanApplyEditorEdit()) return RejectCommand("Editor edits are unavailable.");
		auto* Graph = ResolveInputGraph(Pin);
		auto* Expression = GetMaterialExpression();
		if (!Graph) return RejectCommand("The input pin is unavailable.");
		const auto& InputView = View.Inputs[Pin->DisplayIndex];
		auto& Owner = *Graph->GetMaterialOrFunction();
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(Owner)};
		std::optional<FMaterialRootInputs> Root;
		const auto Input = FindEditableInput(Owner, Expression, InputView, Root);
		if (!Input.Source) return RejectCommand(Input.Message);
		auto* Source = Input.Source->Expression.Get();
		if (!Source || !IsExpressionMember(Owner, Source)) return RejectCommand("The source expression is unavailable.");
		auto Result = InlineValue(Input, Expression, InputView.InputIndex);
		if (!Result) return RejectCommand(Result.error());
		const auto& Value = *Result;
		const auto* LiveLink = Root ? nullptr : Input.Source;
		std::optional<FMaterialNumericInput> Numeric;
		if (Root)
		{
			if (!Input.WriteRootConstant(Value)) return RejectCommand("The constant has an incompatible width.");
			*Input.Source = {};
		}
		else if (Input.Numeric)
		{
			Numeric = *Input.Numeric;
			Numeric->SetConstant(Value);
			Numeric->Connection = {};
		}
		bool bRetained = false;
		if (!Root)
			if (const auto* Material = Cast<DMaterial>(&Owner)) Root = Material->CaptureRootInputs();
		if (Root)
		{
			const auto UsesSource = [&](EMaterialProperty Property) {
				return Root->GetExpressionInputForProperty(Property)->Expression.Get() == Source;
			};
			bRetained = UsesSource(EMaterialProperty::MP_MaterialAttributes)
				|| std::ranges::any_of(FMaterialAttributeDefinitionMap::GetDefinitions(), [&](const auto& Field) { return UsesSource(Field.Property); });
		}
		for (const auto& Node : Candidate.Expressions)
			VisitStoredMaterialInputs(*Node, [&](const FMaterialExpressionInput& Link) {
				bRetained |= &Link != LiveLink && Link.Expression.Get() == Source;
			});
		if (!bRetained)
			std::erase_if(Candidate.Expressions, [&](const auto& Node) { return Node.Get() == Source; });
		FProposedLinks Links;
		if (LiveLink) Links.emplace(LiveLink, FMaterialExpressionInput{});
		FProposedNumerics Numerics;
		if (Numeric) Numerics.emplace(Input.Numeric, std::move(*Numeric));
		return CommitGraphEdit(Owner, bShouldTransact, "Inline Input Node", Candidate, Root ? &*Root : nullptr,
			std::move(Links), {}, std::move(Numerics), [&] { if (Input.Scalar) *Input.Scalar = Value.front(); });
	}

}
