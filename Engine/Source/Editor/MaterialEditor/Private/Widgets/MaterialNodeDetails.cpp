#include "Widgets/MaterialNodeDetails.h"
#include "Widgets/MaterialControls.h"
#include "Graph/MaterialGraphCommands.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphValueTypes.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"

namespace Durin::MaterialEditor::Controls
{
	namespace
	{
		using namespace GraphEditInternals;

		auto TextField(MVerticalBox& Panel, std::string Label, std::string Value, std::function<bool(const std::string&)> Write) -> void
		{
			auto Row = MNew<MHorizontalBox>({});
			Row->AddSlot({.Content = MNew<MLabel>({.Text = Label})});
			auto Input = MNew<MEditableText>({.Text = Value, .OnCommit = [Write = std::move(Write)](const std::string& Next, EMonaTextCommit) {
				return Write(Next);
			}});
			Input->SetName(FName(Label));
			Row->AddSlot({.Content = Input, .Placement = FMonaBoxSize::Fill()});
			Panel.AddSlot({.Content = Row});
		}

		auto Literal(MVerticalBox& Panel, EMaterialProgramValueType Type, FMaterialProgramLiteral Value,
			std::function<bool(FMaterialProgramLiteral)> Submit) -> void
		{
			if (Type > EMaterialProgramValueType::Float4) return;
			auto Row = MNew<MHorizontalBox>({});
			using L = FMaterialProgramLiteral;
			constexpr std::array Members{&L::X, &L::Y, &L::Z, &L::W};
			for (size_t Index = 0; Index <= size_t(Type); ++Index)
			{
				auto Member = Members[Index];
				Row->AddSlot({.Content = Number(std::string(1, "XYZW"[Index]), Value.*Member, [=](double Next) mutable {
					Value.*Member = float(Next);
					return Submit(Value);
				}), .Placement = FMonaBoxSize::Fill()});
			}
			Panel.AddSlot({.Content = Row});
		}

		auto InputDefaults(MVerticalBox& Panel, const FMaterialFunctionSignature& Signature, FMaterialFunctionPort Port,
			std::function<bool(FMaterialFunctionPort)> Write) -> void
		{
			using Kind = EMaterialFunctionDefaultKind;
			Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Advanced", .IsChecked = Port.bAdvanced, .OnChanged = [=](bool Enabled) mutable {
				Port.bAdvanced = Enabled;
				Write(Port);
			}})});
			std::vector<std::pair<Kind, FGuid>> Options;
			std::vector<std::string> Labels;
			std::optional<size_t> Selected;
			ForEachFunctionDefault(Signature, Port, [&](std::string Label, Kind Value, FGuid Id) {
				if (Value == Port.Default.Kind && (Value != Kind::Input || Id == Port.Default.InputId)) Selected = Options.size();
				Labels.push_back(std::move(Label));
				Options.emplace_back(Value, Id);
			});
			Panel.AddSlot({.Content = Choice("Default", std::move(Labels), Selected.value_or(Options.size()), [=](size_t Index) mutable {
				if (Index == Selected) return;
				const auto [Value, Id] = Options[Index];
				Port.Default = {.Kind = Value, .InputId = Id};
				Write(Port);
			})});
			if (Port.Default.Kind == Kind::Numeric)
				Literal(Panel, Port.Type, Port.Default.Numeric, [=](auto Value) mutable {
					Port.Default.Numeric = Value;
					return Write(Port);
				});
			if (Port.Default.Kind == Kind::MaterialAttributes)
				for (const auto& Attribute : FMaterialAttributeDefinitionMap::GetDefinitions())
				{
					const auto Property = Attribute.Property;
					Panel.AddSlot({.Content = MNew<MLabel>({.Text = std::string(Attribute.Name)})});
					Literal(Panel, GetMaterialSurfaceOutputType(Property), std::as_const(Port.Default.Surface).Get(Property).Literal,
						[=](auto Value) mutable {
							Port.Default.Surface.Get(Property).Literal = Value;
							return Write(Port);
						});
				}
		}

		auto PortDetails(MVerticalBox& Panel, FMaterialFunctionPort Port, const FEditNode& Edit) -> void
		{
			std::vector<std::string> Labels;
			for (auto Type : FunctionPortTypes) Labels.emplace_back(GetProgramTypeName(Type));
			const auto Selected = std::ranges::find(FunctionPortTypes, Port.Type) - FunctionPortTypes.begin();
			Panel.AddSlot({.Content = Choice("Type", std::move(Labels), Selected, [Edit, Port](size_t Index) {
				Edit([&](auto& Node) { return Node.SetFunctionPort(ChangeFunctionPortType(Port, FunctionPortTypes[Index])); });
			})});
			Panel.AddSlot({.Content = Number("Order", Port.DisplayOrder, [Edit, Port](double Value) mutable {
				Port.DisplayOrder = int32(Value);
				return Edit([&](auto& Node) { return Node.SetFunctionPort(Port); });
			}, nullptr, true)});
		}

		auto InputDetails(MVerticalBox& Panel, const FMaterialGraphPin& Target, const FEditNode& Edit,
			const std::function<void(FGuid)>& Navigate) -> void
		{
			const auto& View = Target.GetOwningNode()->GetView();
			const auto& Pin = View.Inputs[Target.DisplayIndex];
			auto Label = Pin.Name;
			if (!Target.LinkedTo.empty())
			{
				const auto* Link = Target.LinkedTo.front();
				const auto& Source = Link->GetOwningNode()->GetView();
				if (!Pin.bActive) Label += " (unused)";
				auto Title = std::format("{}  {}.{}", Label, Source.PrimaryLabel, Source.Outputs[Link->DisplayIndex].Name);
				Panel.AddSlot({.Content = MNew<MButton>({.Caption = Title, .OnClick = [Navigate, Id = Source.Node.Id] { Navigate(Id); }})});
				if (!Pin.bSupportsConstant) return;
				Label += " when disconnected";
			}
			else if (Pin.PortId.IsValid())
			{
				Panel.AddSlot({.Content = MNew<MWrappedLabel>({.Text = Label + "  " + DescribeFunctionDefault(Pin.Default)})});
				return;
			}
			else if (Pin.MaterialProperty == EMaterialProperty::MP_Normal)
			{
				Panel.AddSlot({.Content = MNew<MLabel>({.Text = "Default tangent-space normal (0, 0, 1)"})});
				return;
			}
			else if (View.Node.UsesMeshUV(Pin)) Panel.AddSlot({.Content = MNew<MLabel>({.Text = "Mesh UV0"})});

			if (!Pin.bActive) return;
			const auto PinId = Target.GetId();
			if (Pin.bSupportsConstant)
				Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = Label + " constant", .IsChecked = Pin.bUseConstant, .OnChanged = [Edit, PinId](bool Use) {
					Edit([&](auto& Node) { return Node.SetPinUseConstant(Node.FindPinById(PinId), Use); });
				}})});
			if (Pin.InlineDefault.Kind != EMaterialInputDefaultKind::Literal || (Pin.bSupportsConstant && !Pin.bUseConstant)) return;
			Panel.AddSlot({.Content = MNew<MLabel>({.Text = Label})});
			Literal(Panel, Pin.InlineDefault.Type, Pin.InlineDefault.Literal, [Edit, PinId, Default = Pin.InlineDefault](auto Value) mutable {
				Default.Literal = Value;
				return Edit([&](auto& Node) { return Node.PinDefaultValueChanged(Node.FindPinById(PinId), Default); });
			});
		}

		auto CollectionDetails(MVerticalBox& Panel, const DMaterialExpressionCollectionParameter& Expression,
			const FEditNode& Edit, std::function<void(std::string)> Error) -> void
		{
			auto* Collection = Expression.Collection.Get();
			Panel.AddSlot({.Content = Reference("Collection", DMaterialParameterCollection::StaticClass(), Collection,
				[Edit, Id = Expression.ParameterId](DObject* Object) {
					auto* Next = Cast<DMaterialParameterCollection>(Object);
					return Edit([&](auto& Node) {
						if (!Next || Next->GetDeclarations().empty()) return RejectCommand("The collection has no parameters.");
						return SetCollectionInput(Node, Next, Next->FindDeclaration(Id) ? Id : Next->GetDeclarations().front().Id);
					});
				}, std::move(Error), false)});
			if (!Collection) return;
			std::vector<std::string> Labels;
			std::vector<FGuid> Ids;
			for (const auto& Entry : Collection->GetDeclarations())
			{
				Labels.push_back(Entry.Name.ToString());
				Ids.push_back(Entry.Id);
			}
			const auto Index = std::ranges::find(Ids, Expression.ParameterId) - Ids.begin();
			auto Selector = Choice("Parameter", std::move(Labels), Index, [Edit, Ids](size_t Selected) {
				Edit([&](auto& Node) {
					auto* Live = Cast<DMaterialExpressionCollectionParameter>(Node.GetMaterialExpression());
					return SetCollectionInput(Node, Live ? Live->Collection.Get() : nullptr, Ids[Selected]);
				});
			}, "Missing parameter");
			Panel.AddSlot({.Content = Selector});
		}

		auto ParameterDetails(MVerticalBox& Panel, const DMaterialExpressionParameter& Expression,
			const FEditNode& Edit, std::function<void(std::string)> Error, std::weak_ptr<FMaterialParameterPreview> Preview) -> void
		{
			const auto Definition = Expression.GetParameterValue().value();
			auto Set = [Edit](const FMaterialParameterMetadata& Next) {
				return Edit([&](auto& Node) { return SetParameterDefinition(Node, Next); });
			};
			auto Field = [=](auto Member) {
				return [=](auto Value) {
					auto Next = Definition;
					Next.*Member = Value;
					return Set(Next);
				};
			};
			using D = FMaterialParameterMetadata;
			TextField(Panel, "Binding", Definition.Name.ToString(), [Write = Field(&D::Name)](const auto& Text) { return Write(FName(Text)); });
			TextField(Panel, "Display name", Definition.DisplayName, Field(&D::DisplayName));
			TextField(Panel, "Group", Definition.GroupName.ToString(), [Write = Field(&D::GroupName)](const auto& Text) { return Write(FName(Text)); });
			Panel.AddSlot({.Content = Number("Order", Definition.SortOrder, [Write = Field(&D::SortOrder)](double Value) {
				return Value >= std::numeric_limits<int32>::min() && Value <= std::numeric_limits<int32>::max() && Write(int32(Value));
			}, nullptr, true)});

			if (Definition.GetType() == EMaterialParameterType::Texture)
			{
				const bool Cube = Definition.Value.GetTexture().Dimension == EMaterialTextureDimension::TextureCube;
				if (!Expression.GetTextureSampleInfo())
					Panel.AddSlot({.Content = Choice("Dimension", {"2D", "Cube"}, Cube, [Edit](size_t Index) {
						Edit([&](auto& Node) { return Node.SetTextureDimension(Index ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D); });
					})});
				std::vector<std::string> Labels{"Color"};
				if (!Cube) Labels.emplace_back("Normal");
				Labels.emplace_back("Data / Mask");
				const auto Usage = Definition.TextureUsage;
				Panel.AddSlot({.Content = Choice("Usage", Labels, Cube ? size_t(Usage == ETextureUsage::DataMask) : size_t(Usage),
					[Cube, Write = Field(&D::TextureUsage)](size_t Index) {
						Write(Cube && Index == 1 ? ETextureUsage::DataMask : ETextureUsage(Index));
					})});
			}
			else
			{
				using P = EMaterialParameterPresentation;
				const bool Scalar = Definition.GetType() == EMaterialParameterType::Scalar;
				const std::array Options{P::Default, P::Drag, Scalar ? P::Integer : P::Color};
				Panel.AddSlot({.Content = Choice("Display", {"Default", "Drag", Scalar ? "Integer" : "Color"},
					std::ranges::find(Options, Definition.Presentation) - Options.begin(),
					[Options, Write = Field(&D::Presentation)](size_t Index) { Write(Options[Index]); })});
				if (Scalar)
				{
					Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Limit range", .IsChecked = Definition.bHasRange, .OnChanged = Field(&D::bHasRange)})});
					if (Definition.bHasRange)
					{
						Panel.AddSlot({.Content = Number("Minimum", Definition.MinimumValue, Field(&D::MinimumValue))});
						Panel.AddSlot({.Content = Number("Maximum", Definition.MaximumValue, Field(&D::MaximumValue))});
					}
				}
			}
			Parameter(Panel, Definition, Definition.Value, Field(&D::Value), std::move(Error), Preview);
		}

		auto AttributeInputs(MVerticalBox& Panel, DMaterialGraph& Graph, DMaterialGraphNode& Selected, const FEditNode& Edit) -> void
		{
			struct FOutput { FGuid Node, Pin; };
			for (const auto& Attribute : FMaterialAttributeDefinitionMap::GetDefinitions())
			{
				const auto Property = Attribute.Property;
				const auto* Input = Selected.FindInputPin(uint32(Property) + 1);
				std::vector<std::string> Labels{"Keep base value"};
				std::vector<FOutput> Outputs;
				size_t Current = 0;
				for (const auto& Source : Graph.GetNodes())
					for (const auto& Pin : Source->GetPins())
					{
						if (Pin.Direction != EMaterialGraphPinDirection::Output || !Selected.CanSetAttributeInput(Property, &Pin).Allows(true)) continue;
						const auto& View = Source->GetView();
						Outputs.push_back({View.Node.Id, Pin.GetId()});
						const auto& Name = View.Outputs[Pin.DisplayIndex].Name;
						Labels.push_back(std::format("{}{}  ({}, {})", View.PrimaryLabel, Name.empty() ? "" : "." + Name,
							View.Presentation.X, View.Presentation.Y));
						if (Input && std::ranges::contains(Input->LinkedTo, &Pin)) Current = Outputs.size();
					}
				Panel.AddSlot({.Content = Choice(std::string(Attribute.Name), std::move(Labels), Current,
					[Edit, Property, Outputs = std::move(Outputs)](size_t Index) {
						Edit([&](auto& Node) {
							if (!Index) return Node.ClearAttributeInput(Property);
							const auto& Key = Outputs[Index - 1];
							auto* Source = Cast<DMaterialGraph>(Node.GetOuter())->FindNode(Key.Node);
							auto* Pin = Source ? Source->FindPinById(Key.Pin) : nullptr;
							return Pin ? Node.SetAttributeInput(Property, *Pin) : RejectCommand("The attribute source is unavailable.");
						});
					})});
			}
		}

		auto ExpressionDetails(MVerticalBox& Panel, const DMaterialGraph& Graph, DMaterialExpression* Expression,
			const FMaterialGraphNodeView& View, const FEditNode& Edit, std::function<void(std::string)> Error,
			std::weak_ptr<FMaterialParameterPreview> Preview) -> void
		{
			if (Expression->CanRenameNode())
				TextField(Panel, "Name", Expression->GetEditableName(), [Edit](const std::string& Text) {
					return Edit([&](auto& Node) { return Node.OnRenameNode(Text); });
				});
			if (const auto* In = Cast<DMaterialExpressionFunctionInput>(Expression))
			{
				if (auto* Function = Cast<DMaterialFunction>(Graph.GetMaterialOrFunction()))
					InputDefaults(Panel, Function->GetFunctionSignature(), In->Port, [Edit](auto Next) {
						return Edit([&](auto& Node) { return Node.SetFunctionPort(Next); });
					});
				PortDetails(Panel, In->Port, Edit);
			}
			else if (const auto* Out = Cast<DMaterialExpressionFunctionOutput>(Expression))
				PortDetails(Panel, Out->Port, Edit);
			if (View.Node.IsConstant())
				Literal(Panel, View.Node.ResultType, View.Node.GetConstantLiteral(), [Edit, Type = View.Node.ResultType](auto Value) {
					return Edit([&](auto& Node) { return Node.SetConstantValue(MakeParameterValue(Type, Value)); });
				});
			if (auto* Mask = Cast<DMaterialExpressionComponentMask>(Expression))
			{
				auto Channels = Mask->GetChannels();
				auto Row = MNew<MHorizontalBox>({});
				for (size_t Index = 0; Index < Channels.size(); ++Index)
					Row->AddSlot({.Content = MNew<MCheckBox>({.Caption = std::string(1, "RGBA"[Index]), .IsChecked = Channels[Index], .OnChanged = [=](bool Enabled) mutable {
						Channels[Index] = Enabled;
						Edit([&](auto& Node) { return Node.SetComponentMask(Channels); });
					}})});
				Panel.AddSlot({.Content = Row});
			}
			if (auto* Param = Cast<DMaterialExpressionParameter>(Expression))
				ParameterDetails(Panel, *Param, Edit, Error, Preview);
			if (const auto* Literal = Cast<DMaterialExpressionStaticBoolConstant>(Expression))
				Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Value", .IsChecked = Literal->Value, .OnChanged = [Edit](bool Value) {
					Edit([&](auto& Node) { return Node.SetConstantValue(FMaterialParameterValue::MakeStaticSwitch(Value)); });
				}})});
			if (const auto* Bool = Cast<DMaterialExpressionStaticBool>(Expression))
			{
				TextField(Panel, "Name", Bool->Name.ToString(), [Edit, Value = Bool->DefaultValue](const auto& Text) {
					return Edit([&](auto& Node) { return SetStaticBool(Node, FName(Text), Value); });
				});
				Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Default value", .IsChecked = Bool->DefaultValue, .OnChanged = [Edit, Name = Bool->Name](bool Value) {
					Edit([&](auto& Node) { return SetStaticBool(Node, Name, Value); });
				}})});
			}
			auto CustomData = [&](auto* Data) {
				if (!Data) return;
				Panel.AddSlot({.Content = Number("Data index", Data->DataIndex, [Edit, Count = Data->ComponentCount](double Value) {
					return Value >= 0 && Value <= std::numeric_limits<uint32>::max()
						&& Edit([&](auto& Node) { return SetCustomData(Node, uint32(Value), Count); });
				}, nullptr, true)});
				Panel.AddSlot({.Content = Choice("Components", {"1", "2", "3", "4"}, Data->ComponentCount - 1, [Edit, Index = Data->DataIndex](size_t Next) {
					Edit([&](auto& Node) { return SetCustomData(Node, Index, uint32(Next + 1)); });
				})});
			};
			CustomData(Cast<DMaterialExpressionPrimitiveCustomData>(Expression));
			CustomData(Cast<DMaterialExpressionInstanceCustomData>(Expression));
			if (auto* Collection = Cast<DMaterialExpressionCollectionParameter>(Expression))
				CollectionDetails(Panel, *Collection, Edit, Error);
			if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression))
				Panel.AddSlot({.Content = Reference("Function", DMaterialFunctionInterface::StaticClass(), Call->Function.Get(),
					[Edit](DObject* Object) {
						return Edit([&](auto& Node) { return SetFunctionAsset(Node, Cast<DMaterialFunctionInterface>(Object)); });
					}, std::move(Error), false)});
			if (const auto* Mode = Expression->GetTextureSampleReadMode())
				Panel.AddSlot({.Content = Choice("Sampling", {"Implicit", "Level", "Bias", "Grad"}, size_t(*Mode), [Edit](size_t Index) {
					Edit([&](auto& Node) { return SetTextureReadMode(Node, EMaterialTextureReadMode(Index)); });
				})});
			if (const auto* Scene = Cast<DMaterialExpressionSceneTexture>(Expression))
			{
				const auto Id = Scene->SceneTextureId;
				std::vector<std::string> Labels;
				for (const auto& Input : MaterialSceneTextures) Labels.emplace_back(Input.Label);
				Panel.AddSlot({.Content = Choice("Scene input", std::move(Labels), size_t(Id), [Edit, Filtered = Scene->bFiltered](size_t Index) {
					Edit([&](auto& Node) { return SetSceneInput(Node, EMaterialSceneTextureId(Index), Filtered); });
				})});
				if (IsValidMaterialSceneTextureRead(Id, EMaterialSceneTextureFilter::Linear))
					Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Linear filtering", .IsChecked = Scene->bFiltered, .OnChanged = [Edit, Id](bool Enabled) {
						Edit([&](auto& Node) { return SetSceneInput(Node, Id, Enabled); });
					}})});
				else Panel.AddSlot({.Content = MNew<MLabel>({.Text = "Point sampling only"})});
				if (Id == EMaterialSceneTextureId::SceneDepth) Panel.AddSlot({.Content = MNew<MLabel>({.Text = "Positive view Z in world units"})});
				if (Id == EMaterialSceneTextureId::DeviceDepth) Panel.AddSlot({.Content = MNew<MLabel>({.Text = "Raw device depth [0, 1]"})});
			}
			if (auto* Get = Cast<DMaterialExpressionGetMaterialAttributes>(Expression))
				for (const auto& Attribute : FMaterialAttributeDefinitionMap::GetDefinitions())
					Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = std::string(Attribute.Name), .IsChecked = Get->IsSelected(Attribute.Property),
						.OnChanged = [Edit, Id = Attribute.AttributeID](bool Enabled) {
							Edit([&](auto& Node) { return Node.SetAttributeOutputEnabled(Id, Enabled); });
						}})});
		}
	}

	auto BuildNodeDetails(MVerticalBox& Panel, DMaterialGraph& Graph, DMaterialGraphNode& Selected,
		const FEditNode& Edit, std::function<void(FGuid)> Navigate,
		std::function<void(std::string)> Error, std::weak_ptr<FMaterialParameterPreview> Preview) -> void
	{
		auto* Expression = Selected.GetMaterialExpression();
		const auto& View = Selected.GetView();
		if (Expression) ExpressionDetails(Panel, Graph, Expression, View, Edit, std::move(Error), Preview);
		const bool Overrides = Cast<DMaterialExpressionSetMaterialAttributes>(Expression) != nullptr;
		if (Overrides) AttributeInputs(Panel, Graph, Selected, Edit);
		for (const auto& Pin : Selected.GetPins())
		{
			if (Pin.Direction != EMaterialGraphPinDirection::Input) continue;
			const auto& Input = View.Inputs[Pin.DisplayIndex];
			if (Overrides && Input.InputIndex != 0) continue;
			if (!Input.bActive && (Pin.LinkedTo.empty() || Input.MaterialProperty)) continue;
			InputDetails(Panel, Pin, Edit, Navigate);
		}
	}
}
