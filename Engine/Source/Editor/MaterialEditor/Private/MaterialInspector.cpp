#include "FMaterialEditor.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialEditingOperations.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Graph/MaterialGraphValueTypes.h"
#include "MaterialGraphSchema.h"
#include "MaterialFunctionEditingSession.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Widgets/MaterialControls.h"
#include "Widgets/MaterialNodeDetails.h"
#include "Graph/MaterialGraphCommands.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto Literal(MVerticalBox& Panel, EMaterialProgramValueType Type, FMaterialProgramLiteral Value,
			std::function<bool(FMaterialProgramLiteral)> Submit) -> void
		{
			if (Type > EMaterialProgramValueType::Float4) return;
			auto Row = std::make_shared<MHorizontalBox>();
			using L = FMaterialProgramLiteral;
			constexpr std::array Members{&L::X, &L::Y, &L::Z, &L::W};
			for (size_t Index = 0; Index <= size_t(Type); ++Index)
			{
				auto Member = Members[Index];
				Row->AddChild(Controls::Number(std::string(1, "XYZW"[Index]), Value.*Member, [=](double Next) mutable {
					Value.*Member = float(Next);
					return Submit(Value);
				}), FMonaBoxSize::Fill());
			}
			Panel.AddChild(Row);
		}

		auto InputDefaults(MVerticalBox& Panel, const FMaterialFunctionSignature& Signature, FMaterialFunctionPort Port,
			std::function<bool(FMaterialFunctionPort)> Write) -> void
		{
			using Kind = EMaterialFunctionDefaultKind;
			using Type = EMaterialProgramValueType;
			Panel.AddChild(MCheckBox::Create("Advanced", Port.bAdvanced, [=](bool Enabled) mutable {
				Port.bAdvanced = Enabled;
				Write(Port);
			}));
			std::vector<FMaterialFunctionDefault> Options(1);
			std::vector<std::string> Labels{"Required input"};
			auto Add = [&](std::string Label, Kind Value, FGuid Id = {}) {
				Labels.push_back(std::move(Label));
				Options.push_back({.Kind = Value, .InputId = Id});
			};
			if (Port.Type <= Type::Float4) Add("Numeric", Kind::Numeric);
			if (Port.Type == Type::Float2) Add("UV channel 0", Kind::UV0);
			if (Port.Type == Type::MaterialAttributes) Add("Surface", Kind::MaterialAttributes);
			for (const auto& Input : Signature.Inputs)
				if (Input.Type == Port.Type && Input.Id != Port.Id) Add("Use " + Input.Name, Kind::Input, Input.Id);
			auto It = std::ranges::find_if(Options, [&](auto& Option) {
				return Option.Kind == Port.Default.Kind && (Option.Kind != Kind::Input || Option.InputId == Port.Default.InputId);
			});
			Panel.AddChild(Controls::Choice("Default", Labels, It - Options.begin(), [=](size_t Index) mutable {
				Port.Default = Options[Index];
				Write(Port);
			}));
			if (Port.Default.Kind == Kind::Numeric)
				Literal(Panel, Port.Type, Port.Default.Numeric, [=](auto Value) mutable {
					Port.Default.Numeric = Value;
					return Write(Port);
				});
			if (Port.Default.Kind == Kind::MaterialAttributes)
				for (const auto& Attribute : FMaterialAttributeDefinitionMap::GetDefinitions())
				{
					const auto Property = Attribute.Property;
					Panel.AddChild(std::make_shared<MLabel>(std::string(Attribute.Name)));
					Literal(Panel, GetMaterialSurfaceOutputType(Property), GetMaterialSurfaceOutputDefault(std::as_const(Port.Default.Surface), Property),
						[=](auto Value) mutable {
							GetMaterialSurfaceOutputDefault(Port.Default.Surface, Property) = Value;
							return Write(Port);
						});
				}
		}

		auto Configuration(MVerticalBox& Panel, DMaterial& Base,
			std::function<bool(FMaterialConfiguration)> Submit) -> void
		{
			FMaterialConfiguration Config{Base.GetDomain(), Base.GetStaticProperties()};
			Panel.AddChild(Controls::Choice("Domain", {"Surface", "Post process"}, size_t(Config.Domain), [=](size_t Index) mutable {
				Config.Domain = EMaterialDomain(Index);
				if (Config.Domain == EMaterialDomain::PostProcess)
				{
					Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
					Config.Properties.BlendMode = EMaterialBlendMode::Opaque;
					Config.Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
					Config.Properties.bIsSky = false;
				}
				Submit(Config);
			}));
			using P = decltype(Config.Properties);
			auto Field = [&](std::string Label, auto Member, std::vector<std::string> Options = {}) {
				const auto Value = Config.Properties.*Member;
				using T = std::remove_cvref_t<decltype(Value)>;
				auto Write = [=](auto Next) mutable {
					Config.Properties.*Member = static_cast<T>(Next);
					return Submit(Config);
				};
				if constexpr (std::same_as<T, bool>) Panel.AddChild(MCheckBox::Create(Label, Value, Write));
				else if constexpr (std::is_enum_v<T>) Panel.AddChild(Controls::Choice(Label, Options, size_t(Value), Write));
				else Panel.AddChild(Controls::Number(Label, Value, Write, nullptr, std::is_integral_v<T>));
			};
			if (Config.Domain == EMaterialDomain::Surface)
			{
				Field("Blend", &P::BlendMode, {"Opaque", "Masked", "Translucent"});
				Field("Shading", &P::ShadingModel, {"Default lit", "Unlit", "Clear coat", "Single layer water"});
				Field("Depth write", &P::DepthWritePolicy, {"Automatic", "Enabled", "Disabled"});
				Field("Mask threshold", &P::OpacityMaskThreshold);
				Field("Two sided", &P::bTwoSided);
				Field("Sky", &P::bIsSky);
			}
			else
			{
				using L = EBlendableLocation;
				const std::array Locations{L::BL_SceneColorBeforeBloom, L::BL_ReplacingTonemapper, L::BL_SceneColorAfterTonemapping};
				Panel.AddChild(Controls::Choice("Pass", {"Before bloom", "Replacing tonemapper", "After tonemapping"},
					std::ranges::find(Locations, Config.Properties.BlendableLocation) - Locations.begin(), [=](size_t Index) mutable {
						Config.Properties.BlendableLocation = Locations[Index];
						Submit(Config);
					}));
				Field("Priority", &P::BlendablePriority);
				Field("Blendable", &P::bIsBlendable);
				Field("Output alpha", &P::bBlendableOutputAlpha);
			}
		}
	}

	auto FMaterialEditor::BuildInspector(const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void
	{
		auto Panel = std::make_shared<MVerticalBox>();
		Panel->SetEnabled(!IsReadOnly());
		InspectorSlot->SetContent(Panel);
		const auto Current = [Weak = std::weak_ptr(std::static_pointer_cast<FMaterialEditor>(shared_from_this())),
			View = std::weak_ptr(Canvas), Revision = Canvas->Revision]() -> std::shared_ptr<FMaterialGraphCanvas> {
			auto Self = Weak.lock();
			auto Draft = View.lock();
			if (!Self || !Self->IsActiveEditor() || Self->IsReadOnly() || !Draft || Draft->Revision != Revision
				|| Draft->EditorGraph->GetMaterialOrFunction() != Self->GetWorkingObject()) return {};
			return Draft;
		};
		auto Heading = [&](std::string Label) { Panel->AddChild(std::make_shared<MLabel>(Label, &FMonaStyles::Heading)); };
		auto* Base = Cast<DMaterial>(GetWorkingObject());
		ParameterPreview = Base ? std::make_shared<FMaterialParameterPreview>(Base) : nullptr;
		auto* Selected = Canvas->ResolveSingleSelectedNode();
		if (!Base)
		{
			const auto& Session = GetFunctionSession();
			std::vector<std::string> Names;
			std::vector<FGuid> Ids;
			for (const auto& Port : Session->Function()->GetFunctionSignature().Outputs)
			{
				Names.push_back(Port.Name);
				Ids.push_back(Port.Id);
			}
			if (!Ids.empty())
				Panel->AddChild(Controls::Choice("Preview output", Names,
					std::ranges::find(Ids, Session->Preview.GetOutput()) - Ids.begin(), [Weak = std::weak_ptr(Session), Ids](size_t Index) {
						if (auto Draft = Weak.lock()) Draft->Preview.SelectOutput(Ids[Index]);
					}));
		}
		else if ((!Selected || Canvas->IsMaterialRootSelected()) && ProfileSettings->bDetailsVisible)
		{
			Heading("Material");
			Configuration(*Panel, *Base, [Current](auto Value) {
				auto C = Current();
				return C && C->CheckCommand(MaterialEditing::SetConfiguration(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Value));
			});
			Panel->AddChild(MCheckBox::Create("Use material attributes", Base->UsesMaterialAttributes(), [Current](bool Use) {
				if (auto C = Current()) C->CheckCommand(MaterialEditing::SetUseMaterialAttributes(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Use));
			}));
		}
		if (Selected && ProfileSettings->bDetailsVisible)
		{
			const auto& View = Selected->GetView();
			Heading(View.PrimaryLabel);
			auto Edit = [Current, Id = View.Node.Id](auto Apply) {
				auto C = Current();
				auto* Node = C ? C->EditorGraph->FindNode(Id) : nullptr;
				return Node && Node == C->ResolveSingleSelectedNode() && C->CheckCommand(Apply(*Node));
			};
			Controls::BuildNodeDetails(*Panel, *Canvas->EditorGraph, *Selected, Edit,
				[Current](auto Error) { if (auto C = Current()) C->ReportError(Error); }, ParameterPreview);
			auto* Expression = Selected->GetMaterialExpression();
			if (Expression && Expression->CanRenameNode())
				Panel->AddChild(std::make_shared<MEditableText>(Expression->GetEditableName(), [Edit](const std::string& Text, EMonaTextCommit) {
					return Edit([&](auto& Node) { return Node.OnRenameNode(Text); });
				}));
			if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression); Call && Call->Function)
				Panel->AddChild(MButton::Create("Open function", [Current, Path = Call->Function->GetObjectPath()] {
					if (auto C = Current(); C && C->Services.OpenFunction) C->Services.OpenFunction(Path);
				}));
			if (auto* Mask = Cast<DMaterialExpressionComponentMask>(Expression))
			{
				auto Channels = Mask->GetChannels();
				auto Row = std::make_shared<MHorizontalBox>();
				for (size_t Index = 0; Index < Channels.size(); ++Index)
					Row->AddChild(MCheckBox::Create(std::string(1, "RGBA"[Index]), Channels[Index], [=](bool Enabled) mutable {
						Channels[Index] = Enabled;
						Edit([&](auto& Node) { return Node.SetComponentMask(Channels); });
					}));
				Panel->AddChild(Row);
			}
			if (View.Node.IsConstant())
			{
				Panel->AddChild(Controls::Choice("Type", {"Float", "Float2", "Float3", "Float4"}, size_t(View.Node.ResultType),
					[Edit, Value = View.Node.GetConstantLiteral()](size_t Index) {
						Edit([&](auto& Node) { return Node.SetConstantValue(MakeParameterValue(EMaterialProgramValueType(Index), Value)); });
					}));
				Literal(*Panel, View.Node.ResultType, View.Node.GetConstantLiteral(), [Edit, Type = View.Node.ResultType](auto Value) {
					return Edit([&](auto& Node) { return Node.SetConstantValue(MakeParameterValue(Type, Value)); });
				});
				if (Base) Panel->AddChild(MButton::Create("Convert to parameter", [Current, Id = View.Node.Id] {
					if (auto C = Current()) C->ConvertConstant(Id);
				}));
			}
			auto* In = Cast<DMaterialExpressionFunctionInput>(Expression);
			auto* Out = Cast<DMaterialExpressionFunctionOutput>(Expression);
			if (In || Out)
			{
				auto Port = In ? In->Port : Out->Port;
				if (In) InputDefaults(*Panel, GetFunctionSession()->Function()->GetFunctionSignature(), Port, [Edit](auto Next) {
					return Edit([&](auto& Node) { return Node.SetFunctionPort(Next); });
				});
				Panel->AddChild(Controls::Choice("Type", {"Float", "Float2", "Float3", "Float4", "Texture2D", "TextureCube", "Material attributes"},
					size_t(Port.Type), [Edit, Port](size_t Index) mutable {
						Port.Type = EMaterialProgramValueType(Index);
						if (Port.Default.IsSet()) Port.Default = {.Kind = InitialFunctionDefault(Port.Type)};
						Edit([&](auto& Node) { return Node.SetFunctionPort(Port); });
					}));
				Panel->AddChild(Controls::Number("Order", Port.DisplayOrder, [Edit, Port](double Value) mutable {
					Port.DisplayOrder = int32(Value);
					return Edit([&](auto& Node) { return Node.SetFunctionPort(Port); });
				}, nullptr, true));
			}
			const auto* Mode = Expression ? Expression->GetTextureSampleReadMode() : nullptr;
			const bool Overrides = Cast<DMaterialExpressionSetMaterialAttributes>(Expression) != nullptr;
			for (const auto& Pin : View.Inputs)
			{
				if (Overrides && Pin.InputIndex != 0) continue; // Attribute selectors own override links.
				auto* Target = Selected->FindInputPin(Pin);
				if (!Target) continue;
				const auto PinId = Target->GetId();
				const auto* Upstream = Target->LinkedTo.empty() ? nullptr : Target->LinkedTo.front();
				if (!Pin.bActive && (!Upstream || !Mode)) continue;
				auto Label = Pin.Name;
				if (!Pin.bActive) Label += " (unused)";
				else if (Mode && Label == "Mip Value") Label = *Mode == EMaterialTextureReadMode::Level ? "Mip level" : "Mip bias";
				if (Upstream)
				{
					const auto& Source = Upstream->GetOwningNode()->GetView();
					auto Row = std::make_shared<MHorizontalBox>();
					auto Title = std::format("{}  {}.{}", Label, Source.PrimaryLabel, Source.Outputs[Upstream->DisplayIndex].Name);
					Row->AddChild(MButton::Create(Title, [Current, Id = Source.Node.Id] {
						if (auto C = Current()) C->SelectAndFrame(Id);
					}), FMonaBoxSize::Fill());
					Row->AddChild(MButton::Create("Disconnect", [Current, Handle = FMaterialGraphCanvas::FPinHandle(*Target)] {
						if (auto C = Current())
							if (auto* Input = Handle.Resolve(*C->EditorGraph)) C->EditorGraph->GetSchema().BreakPinLinks(Input);
					}));
					Panel->AddChild(Row);
					if (Pin.bActive && Source.Node.IsConstant() && !Pin.PortId.IsValid() && Pin.MaterialProperty != EMaterialProperty::MP_Normal
						&& (Pin.bSupportsConstant || Pin.InlineDefault.Kind == EMaterialInputDefaultKind::Literal)
						&& (!GraphEditInternals::UsesVectorConstantNodes(Expression) || Source.Node.ResultType == EMaterialProgramValueType::Float))
						Panel->AddChild(MButton::Create("Inline constant", [Edit, PinId] {
							Edit([&](auto& Node) { return Node.InlineInputNode(Node.FindPinById(PinId)); });
						}));
					if (!Pin.bActive || !Pin.bSupportsConstant) continue;
					Label += " when disconnected";
				}
				if (Pin.MaterialProperty == EMaterialProperty::MP_Normal)
				{
					Panel->AddChild(std::make_shared<MLabel>("Default tangent-space normal (0, 0, 1)"));
					continue;
				}
				const bool InheritedUV = Pin.bSupportsConstant && !Pin.bUseConstant && View.Node.IsSampleUVInput(Pin.InputIndex);
				const bool FunctionPin = Pin.PortId.IsValid();
				if (!Upstream && FunctionPin)
					Panel->AddChild(std::make_shared<MWrappedLabel>(Label + "  " + DescribeFunctionDefault(Pin.Default)));
				if (!Upstream && InheritedUV) Panel->AddChild(std::make_shared<MLabel>("Mesh UV0"));
				if (!Upstream && !InheritedUV && Pin.SourceType <= EMaterialProgramValueType::Float4 && Pin.MaterialProperty != EMaterialProperty::MP_MaterialAttributes)
				{
					auto Actions = std::make_shared<MHorizontalBox>();
					if (Base && (!Pin.Default.IsSet() || Pin.Default.Kind == EMaterialFunctionDefaultKind::Numeric)
						&& (!Pin.MaterialProperty || MaterialEditing::CanPromoteSurfaceOutput(*Base, *Pin.MaterialProperty)))
						Actions->AddChild(MButton::Create("Promote " + Label, [Edit, PinId] {
							Edit([&](auto& Node) { return Cast<DMaterialGraph>(Node.GetOuter())->PromoteInputToParameter(Node.FindPinById(PinId)); });
						}), FMonaBoxSize::Fill());
					if ((FunctionPin && Target->SourceIndex >= 0) || Pin.InlineDefault.Kind == EMaterialInputDefaultKind::Literal)
						Actions->AddChild(MButton::Create(FunctionPin ? "Connect constant" : "Extract constant", [Edit, PinId] {
							Edit([&](auto& Node) {
								return Node.ExtractInputDefault(Node.FindPinById(PinId)) ? FMaterialGraphCommandResult{}
									: GraphEditInternals::RejectCommand("Cannot extract a constant from this input.");
							});
						}), FMonaBoxSize::Fill());
					Panel->AddChild(Actions);
				}
				if (Pin.bSupportsConstant)
					Panel->AddChild(MCheckBox::Create(Label + " constant", Pin.bUseConstant, [Edit, PinId](bool Use) {
						Edit([&](auto& Node) { return Node.SetPinUseConstant(Node.FindPinById(PinId), Use); });
					}));
				if (Pin.InlineDefault.Kind != EMaterialInputDefaultKind::Literal || (Pin.bSupportsConstant && !Pin.bUseConstant)) continue;
				Panel->AddChild(std::make_shared<MLabel>(Label));
				Literal(*Panel, Pin.InlineDefault.Type, Pin.InlineDefault.Literal, [Edit, PinId, Default = Pin.InlineDefault](auto Value) mutable {
					Default.Literal = Value;
					return Edit([&](auto& Node) { return Node.PinDefaultValueChanged(Node.FindPinById(PinId), Default); });
				});
			}
		}
		if (!Base || !ProfileSettings->bParametersVisible) return;
		Heading("Parameters");
		for (const auto& Definition : Base->GetParameterDefinitions())
		{
			auto Id = Definition.Id;
			auto Row = std::make_shared<MHorizontalBox>();
			Row->AddChild(std::make_shared<MEditableText>(Definition.Name.ToString(), [Current, Id](const std::string& Text, EMonaTextCommit) {
				auto C = Current();
				return C && C->CheckCommand(MaterialEditing::RenameParameter(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Id, FName(Text)));
			}), FMonaBoxSize::Fill());
			Row->AddChild(MButton::Create("Find", [Current, Id] {
				if (auto C = Current())
					for (const auto& Node : C->EditorGraph->GetNodes())
						if (Node->GetView().Node.GetParameterId() == Id) { C->SelectAndFrame(Node->GetView().Node.Id); break; }
			}));
			Panel->AddChild(Row);
			Controls::Parameter(*Panel, Definition, Definition.Value, [Current, Id](auto Value) {
				auto C = Current();
				return C && C->CheckCommand(MaterialEditing::SetParameterDefault(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Id, Value));
			}, [Current](auto Error) { if (auto C = Current()) C->ReportError(Error); }, ParameterPreview);
		}
	}
}
