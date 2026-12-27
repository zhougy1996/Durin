#include "Widgets/MaterialNodeDetails.h"
#include "Widgets/MaterialControls.h"
#include "Graph/MaterialGraphCommands.h"
#include "MaterialGraph.h"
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

namespace Durin::MaterialEditor::Controls
{
	namespace
	{
		using namespace GraphEditInternals;

		auto TextField(MVerticalBox& Panel, std::string Label, std::string Value, std::function<bool(const std::string&)> Write) -> void
		{
			auto Row = std::make_shared<MHorizontalBox>();
			Row->AddChild(std::make_shared<MLabel>(Label));
			auto Input = std::make_shared<MEditableText>(Value, [Write = std::move(Write)](const std::string& Next, EMonaTextCommit) {
				return Write(Next);
			});
			Input->SetName(FName(Label));
			Row->AddChild(Input, FMonaBoxSize::Fill());
			Panel.AddChild(Row);
		}

		auto CollectionDetails(MVerticalBox& Panel, const DMaterialExpressionCollectionParameter& Expression,
			const FEditNode& Edit, std::function<void(std::string)> Error) -> void
		{
			auto* Collection = Expression.Collection.Get();
			Panel.AddChild(Reference("Collection", DMaterialParameterCollection::StaticClass(), Collection,
				[Edit, Id = Expression.ParameterId](DObject* Object) {
					auto* Next = Cast<DMaterialParameterCollection>(Object);
					return Edit([&](auto& Node) {
						if (!Next || Next->GetDeclarations().empty()) return RejectCommand("The collection has no parameters.");
						return SetCollectionInput(Node, Next, Next->FindDeclaration(Id) ? Id : Next->GetDeclarations().front().Id);
					});
				}, std::move(Error), false));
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
			});
			if (!Selector->GetSelection()) Selector->SetSelection({}, "Missing parameter");
			Panel.AddChild(Selector);
		}

		auto ParameterDetails(MVerticalBox& Panel, const DMaterialExpressionParameter& Expression,
			const FEditNode& Edit, std::function<void(std::string)> Error, std::weak_ptr<FMaterialParameterPreview> Preview) -> void
		{
			const auto Definition = Expression.GetParameterDefinition();
			auto Set = [Edit](const FMaterialParameterDefinition& Next) {
				return Edit([&](auto& Node) { return SetParameterDefinition(Node, Next); });
			};
			auto Field = [=](auto Member) {
				return [=](auto Value) {
					auto Next = Definition;
					Next.*Member = Value;
					return Set(Next);
				};
			};
			using D = FMaterialParameterDefinition;
			TextField(Panel, "Binding", Definition.Name.ToString(), [Write = Field(&D::Name)](const auto& Text) { return Write(FName(Text)); });
			TextField(Panel, "Display name", Definition.DisplayName, Field(&D::DisplayName));
			TextField(Panel, "Group", Definition.GroupName.ToString(), [Write = Field(&D::GroupName)](const auto& Text) { return Write(FName(Text)); });
			Panel.AddChild(Number("Order", Definition.SortOrder, [Write = Field(&D::SortOrder)](double Value) {
				return Value >= std::numeric_limits<int32>::min() && Value <= std::numeric_limits<int32>::max() && Write(int32(Value));
			}, nullptr, true));

			if (Definition.Type == EMaterialParameterType::Texture)
			{
				const bool Cube = Definition.Value.GetTexture().Dimension == EMaterialTextureDimension::TextureCube;
				if (!Expression.GetTextureSampleInfo())
					Panel.AddChild(Choice("Dimension", {"2D", "Cube"}, Cube, [Edit](size_t Index) {
						Edit([&](auto& Node) { return Node.SetTextureDimension(Index ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D); });
					}));
				std::vector<std::string> Labels{"Color"};
				if (!Cube) Labels.emplace_back("Normal");
				Labels.emplace_back("Data / Mask");
				const auto Usage = Definition.TextureUsage;
				Panel.AddChild(Choice("Usage", Labels, Cube ? size_t(Usage == ETextureUsage::DataMask) : size_t(Usage),
					[Cube, Write = Field(&D::TextureUsage)](size_t Index) {
						Write(Cube && Index == 1 ? ETextureUsage::DataMask : ETextureUsage(Index));
					}));
			}
			else
			{
				using P = EMaterialParameterPresentation;
				const bool Scalar = Definition.Type == EMaterialParameterType::Scalar;
				const std::array Options{P::Default, P::Drag, Scalar ? P::Integer : P::Color};
				Panel.AddChild(Choice("Display", {"Default", "Drag", Scalar ? "Integer" : "Color"},
					std::ranges::find(Options, Definition.Presentation) - Options.begin(),
					[Options, Write = Field(&D::Presentation)](size_t Index) { Write(Options[Index]); }));
				if (Scalar)
				{
					Panel.AddChild(MCheckBox::Create("Limit range", Definition.bHasRange, Field(&D::bHasRange)));
					if (Definition.bHasRange)
					{
						Panel.AddChild(Number("Minimum", Definition.MinimumValue, Field(&D::MinimumValue)));
						Panel.AddChild(Number("Maximum", Definition.MaximumValue, Field(&D::MaximumValue)));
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
				Panel.AddChild(Choice(std::string(Attribute.Name), std::move(Labels), Current,
					[Edit, Property, Outputs = std::move(Outputs)](size_t Index) {
						Edit([&](auto& Node) {
							if (!Index) return Node.ClearAttributeInput(Property);
							const auto& Key = Outputs[Index - 1];
							auto* Source = Cast<DMaterialGraph>(Node.GetOuter())->FindNode(Key.Node);
							auto* Pin = Source ? Source->FindPinById(Key.Pin) : nullptr;
							return Pin ? Node.SetAttributeInput(Property, *Pin) : RejectCommand("The attribute source is unavailable.");
						});
					}));
			}
		}
	}

	auto BuildNodeDetails(MVerticalBox& Panel, DMaterialGraph& Graph, DMaterialGraphNode& Selected,
		const FEditNode& Edit, std::function<void(std::string)> Error, std::weak_ptr<FMaterialParameterPreview> Preview) -> void
	{
		auto* Expression = Selected.GetMaterialExpression();
		if (!Expression) return;
		if (auto* Param = Cast<DMaterialExpressionParameter>(Expression))
			ParameterDetails(Panel, *Param, Edit, Error, Preview);
		if (const auto* Bool = Cast<DMaterialExpressionStaticBool>(Expression))
		{
			TextField(Panel, "Name", Bool->Name.ToString(), [Edit, Value = Bool->DefaultValue](const auto& Text) {
				return Edit([&](auto& Node) { return SetStaticBool(Node, FName(Text), Value); });
			});
			Panel.AddChild(MCheckBox::Create("Default value", Bool->DefaultValue, [Edit, Name = Bool->Name](bool Value) {
				Edit([&](auto& Node) { return SetStaticBool(Node, Name, Value); });
			}));
		}
		auto CustomData = [&](auto* Data) {
			if (!Data) return;
			Panel.AddChild(Number("Data index", Data->DataIndex, [Edit, Count = Data->ComponentCount](double Value) {
				return Value >= 0 && Value <= std::numeric_limits<uint32>::max()
					&& Edit([&](auto& Node) { return SetCustomData(Node, uint32(Value), Count); });
			}, nullptr, true));
			Panel.AddChild(Choice("Components", {"1", "2", "3", "4"}, Data->ComponentCount - 1, [Edit, Index = Data->DataIndex](size_t Next) {
				Edit([&](auto& Node) { return SetCustomData(Node, Index, uint32(Next + 1)); });
			}));
		};
		CustomData(Cast<DMaterialExpressionPrimitiveCustomData>(Expression));
		CustomData(Cast<DMaterialExpressionInstanceCustomData>(Expression));
		if (auto* Collection = Cast<DMaterialExpressionCollectionParameter>(Expression))
			CollectionDetails(Panel, *Collection, Edit, Error);
		if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression))
			Panel.AddChild(Reference("Function", DMaterialFunctionInterface::StaticClass(), Call->Function.Get(),
				[Edit](DObject* Object) {
					return Edit([&](auto& Node) { return SetFunctionAsset(Node, Cast<DMaterialFunctionInterface>(Object)); });
				}, std::move(Error), false));
		if (const auto* Mode = Expression->GetTextureSampleReadMode())
			Panel.AddChild(Choice("Sampling", {"Implicit", "Level", "Bias", "Grad"}, size_t(*Mode), [Edit](size_t Index) {
				Edit([&](auto& Node) { return SetTextureReadMode(Node, EMaterialTextureReadMode(Index)); });
			}));
		if (const auto* Scene = Cast<DMaterialExpressionSceneTexture>(Expression))
		{
			const auto Id = Scene->SceneTextureId;
			std::vector<std::string> Labels;
			for (const auto& Input : MaterialSceneTextures) Labels.emplace_back(Input.Label);
			Panel.AddChild(Choice("Scene input", std::move(Labels), size_t(Id), [Edit, Filtered = Scene->bFiltered](size_t Index) {
				Edit([&](auto& Node) { return SetSceneInput(Node, EMaterialSceneTextureId(Index), Filtered); });
			}));
			if (IsValidMaterialSceneTextureRead(Id, EMaterialSceneTextureFilter::Linear))
				Panel.AddChild(MCheckBox::Create("Linear filtering", Scene->bFiltered, [Edit, Id](bool Enabled) {
					Edit([&](auto& Node) { return SetSceneInput(Node, Id, Enabled); });
				}));
			else Panel.AddChild(std::make_shared<MLabel>("Point sampling only"));
			if (Id == EMaterialSceneTextureId::SceneDepth) Panel.AddChild(std::make_shared<MLabel>("Positive view Z in world units"));
			if (Id == EMaterialSceneTextureId::DeviceDepth) Panel.AddChild(std::make_shared<MLabel>("Raw device depth [0, 1]"));
		}
		if (auto* Get = Cast<DMaterialExpressionGetMaterialAttributes>(Expression))
			for (const auto& Attribute : FMaterialAttributeDefinitionMap::GetDefinitions())
				Panel.AddChild(MCheckBox::Create(std::string(Attribute.Name), Get->IsSelected(Attribute.Property),
					[Edit, Id = Attribute.AttributeID](bool Enabled) {
						Edit([&](auto& Node) { return Node.SetAttributeOutputEnabled(Id, Enabled); });
					}));
		if (Cast<DMaterialExpressionSetMaterialAttributes>(Expression)) AttributeInputs(Panel, Graph, Selected, Edit);
	}
}
