#include "FMaterialEditor.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialGraphCommands.h"
#include "Materials/MaterialExpressionParameter.h"
#include "MaterialFunctionEditingSession.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Widgets/MaterialControls.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MaterialNodeDetails.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto Configuration(MVerticalBox& Panel, DMaterial& Base,
			std::function<bool(FMaterialConfiguration)> Submit) -> void
		{
			FMaterialConfiguration Config{Base.GetDomain(), Base.GetStaticProperties()};
			Panel.AddSlot({.Content = Controls::Choice("Domain", {"Surface", "Post process"}, size_t(Config.Domain), [=](size_t Index) mutable {
				Config.Domain = EMaterialDomain(Index);
				if (Config.Domain == EMaterialDomain::PostProcess)
				{
					Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
					Config.Properties.BlendMode = EMaterialBlendMode::Opaque;
					Config.Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
					Config.Properties.bIsSky = false;
				}
				Submit(Config);
			})});
			using P = decltype(Config.Properties);
			auto Field = [&](std::string Label, auto Member, std::vector<std::string> Options = {}) {
				const auto Value = Config.Properties.*Member;
				using T = std::remove_cvref_t<decltype(Value)>;
				auto Write = [=](auto Next) mutable {
					Config.Properties.*Member = static_cast<T>(Next);
					return Submit(Config);
				};
				if constexpr (std::same_as<T, bool>) Panel.AddSlot({.Content = MNew<MCheckBox>({.Caption = Label, .IsChecked = Value, .OnChanged = Write})});
				else if constexpr (std::is_enum_v<T>) Panel.AddSlot({.Content = Controls::Choice(Label, Options, size_t(Value), Write)});
				else Panel.AddSlot({.Content = Controls::Number(Label, Value, Write, nullptr, std::is_integral_v<T>)});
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
				Panel.AddSlot({.Content = Controls::Choice("Pass", {"Before bloom", "Replacing tonemapper", "After tonemapping"},
					std::ranges::find(Locations, Config.Properties.BlendableLocation) - Locations.begin(), [=](size_t Index) mutable {
						Config.Properties.BlendableLocation = Locations[Index];
						Submit(Config);
					})});
				Field("Priority", &P::BlendablePriority);
				Field("Blendable", &P::bIsBlendable);
				Field("Output alpha", &P::bBlendableOutputAlpha);
			}
		}
	}

	class FMaterialEditor::MInspector final : public MVerticalBox
	{
		struct FSelection
		{
			std::optional<FGuid> Node;
			bool Root;
			FGuid Output;
			auto operator==(const FSelection&) const -> bool = default;
		};

		std::weak_ptr<FMaterialEditor> Owner;
		std::weak_ptr<FMaterialGraphCanvas> View;
		TMonaAttribute<std::optional<FSelection>, EMonaInvalidateWidgetReason::None> Selection;
		std::shared_ptr<MSizeBox> Output = MNew<MSizeBox>({});
		std::shared_ptr<MSizeBox> Details = MNew<MSizeBox>({});
		struct FParameterRow
		{
			FMaterialParameterMetadata Definition;
			std::shared_ptr<MSizeBox> Slot;
		};
		std::shared_ptr<MVerticalBox> Parameters = MNew<MVerticalBox>({});
		std::vector<FParameterRow> Rows;

		auto ReadSelection() const -> std::optional<FSelection>
		{
			auto Editor = Owner.lock();
			auto Canvas = View.lock();
			if (!Editor || !Editor->IsEditorOpen() || !Canvas || Editor->MountedCanvas.lock() != Canvas
				|| !Editor->GetWorkingObject() || Canvas->EditorGraph->GetMaterialOrFunction() != Editor->GetWorkingObject()) return {};
			auto* Node = Canvas->ResolveSingleSelectedNode();
			return FSelection{Node ? std::optional(Node->GetView().Node.Id) : std::nullopt,
				Canvas->IsMaterialRootSelected(), Editor->IsFunctionEditor() ? Editor->GetFunctionSession()->Preview.GetOutput() : FGuid{}};
		}

		// A retained section can survive unrelated graph edits. Retired controls must never edit its replacement.
		auto Guard(const std::shared_ptr<MVerticalBox>& Panel)
		{
			return [Weak = std::weak_ptr(std::static_pointer_cast<MInspector>(shared_from_this())),
				Section = std::weak_ptr(Panel)]() -> std::shared_ptr<FMaterialGraphCanvas> {
				auto Self = Weak.lock();
				auto Row = Section.lock();
				if (!Self || !Row || !Row->IsMounted()) return {};
				auto Editor = Self->Owner.lock();
				if (!Editor || !Editor->IsActiveEditor() || Editor->IsReadOnly()
					|| !Self->Selection.Get() || Self->Selection.Get() != Self->ReadSelection()) return {};
				return Self->View.lock();
			};
		}

		auto RefreshOutput(FMaterialEditor& Editor) -> void
		{
			auto Panel = MNew<MVerticalBox>({});
			auto Current = Guard(Panel);
			const auto& Session = Editor.GetFunctionSession();
			std::vector<std::string> Names;
			std::vector<FGuid> Ids;
			for (const auto& Port : Session->Function()->GetFunctionSignature().Outputs)
			{
				Names.push_back(Port.Name);
				Ids.push_back(Port.Id);
			}
			if (!Ids.empty())
				Panel->AddSlot({.Content = Controls::Choice("Preview output", Names,
					std::ranges::find(Ids, Session->Preview.GetOutput()) - Ids.begin(), [Current, Weak = std::weak_ptr(Session), Ids](size_t Index) {
						if (auto Draft = Weak.lock(); Draft && Current()) Draft->Preview.SelectOutput(Ids[Index]);
					})});
			Output->SetContent(Panel);
		}

		auto RefreshDetails(FMaterialEditor& Editor, const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void
		{
			auto* Base = Cast<DMaterial>(Editor.GetWorkingObject());
			auto* Selected = Canvas->ResolveSingleSelectedNode();
			auto Panel = MNew<MVerticalBox>({});
			auto Current = Guard(Panel);
			auto Heading = [&](std::string Label) { Panel->AddSlot({.Content = MNew<MLabel>({.Text = Label, .Role = "Heading"})}); };
			if (Base && (!Selected || Canvas->IsMaterialRootSelected()))
			{
				Heading("Material");
				Configuration(*Panel, *Base, [Current](auto Value) {
					auto C = Current();
					return C && C->CheckCommand(MaterialEditing::SetConfiguration(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Value));
				});
				Panel->AddSlot({.Content = MNew<MCheckBox>({.Caption = "Use material attributes", .IsChecked = Base->UsesMaterialAttributes(), .OnChanged = [Current](bool Use) {
					if (auto C = Current()) C->CheckCommand(MaterialEditing::SetUseMaterialAttributes(*Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()), Use));
				}})});
			}
			if (Selected)
			{
				const auto& NodeView = Selected->GetView();
				Heading(NodeView.PrimaryLabel);
				auto Edit = [Current, Id = NodeView.Node.Id](auto Apply) {
					auto C = Current();
					auto* Node = C ? C->EditorGraph->FindNode(Id) : nullptr;
					return Node && Node == C->ResolveSingleSelectedNode() && C->CheckCommand(Apply(*Node));
				};
				Controls::BuildNodeDetails(*Panel, *Canvas->EditorGraph, *Selected, Edit,
					[Current](FGuid Id) { if (auto C = Current()) C->SelectAndFrame(Id); },
					[Current](auto Error) { if (auto C = Current()) C->ReportError(Error); }, Editor.ParameterPreview);
				if (!NodeView.FunctionPath.empty())
					Panel->AddSlot({.Content = MNew<MButton>({.Caption = "Open function", .OnClick = [Current, Id = NodeView.Node.Id] {
						if (auto C = Current())
							if (auto* Node = C->ResolveSingleSelectedNode(); Node && Node->GetView().Node.Id == Id) C->OpenNode(*Node);
					}})});
			}
			Details->SetContent(Panel);
		}

		auto RefreshParameters(FMaterialEditor& Editor, DMaterialGraph& Graph) -> void
		{
			std::vector<FMaterialParameterMetadata> Definitions;
			std::unordered_set<FGuid> Seen;
			for (const auto& Node : Graph.GetNodes())
				if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Node->GetMaterialExpression());
					Parameter && Seen.insert(Parameter->Metadata.Id).second)
					Definitions.push_back(Parameter->GetParameterValue().value());
			std::ranges::sort(Definitions, {}, &FMaterialParameterMetadata::Id);
			while (Rows.size() > Definitions.size())
			{
				Parameters->RemoveChild(Rows.back().Slot);
				Rows.pop_back();
			}
			for (size_t Index = 0; Index < Definitions.size(); ++Index)
			{
				const auto& Definition = Definitions[Index];
				if (Index == Rows.size())
				{
					Rows.push_back({Definition, MNew<MSizeBox>({})});
					Parameters->AddSlot({.Content = Rows.back().Slot});
				}
				else
				{
					if (Rows[Index].Definition == Definition) continue;
					Rows[Index].Definition = Definition;
				}
				auto Panel = MNew<MVerticalBox>({});
				auto Current = Guard(Panel);
				auto Id = Definition.Id;
				auto Row = MNew<MHorizontalBox>({});
				Row->AddSlot({.Content = MNew<MEditableText>({.Text = Definition.Name.ToString(), .OnCommit = [Current, Id](const std::string& Text, EMonaTextCommit) {
					auto C = Current();
					return C && C->CheckCommand(MaterialEditing::RenameParameter(*C->EditorGraph->GetMaterialOrFunction(), Id, FName(Text)));
				}}), .Placement = FMonaBoxSize::Fill()});
				Row->AddSlot({.Content = MNew<MButton>({.Caption = "Find", .OnClick = [Current, Id] {
					if (auto C = Current())
						for (const auto& Node : C->EditorGraph->GetNodes())
							if (Node->GetView().Node.GetParameterId() == Id) { C->SelectAndFrame(Node->GetView().Node.Id); break; }
				}})});
				Panel->AddSlot({.Content = Row});
				Controls::Parameter(*Panel, Definition, Definition.Value, [Current, Id](auto Value) {
					auto C = Current();
					if (!C) return false;
					for (const auto& Node : C->EditorGraph->GetNodes())
						if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Node->GetMaterialExpression());
							Parameter && Parameter->Metadata.Id == Id)
						{
							auto Next = Parameter->GetParameterValue().value();
							Next.Value = Value;
							return C->CheckCommand(GraphEditInternals::SetParameterDefinition(*Node, Next));
						}
					return false;
				}, [Current](auto Error) { if (auto C = Current()) C->ReportError(Error); }, Editor.ParameterPreview);
				Rows[Index].Slot->SetContent(Panel);
			}
		}

		std::optional<FSelection> Previous;

	public:
		auto Initialize(const std::shared_ptr<FMaterialEditor>& Host, const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> void
		{
			Owner = Host;
			const auto Weak = Owner;
			View = Canvas;
			Canvas->InvalidateInspector = [Inspector = std::weak_ptr(std::static_pointer_cast<MInspector>(shared_from_this()))] {
				if (auto Self = Inspector.lock())
				{
					Self->Previous.reset();
					Self->Selection.SetLocal(*Self, {});
				}
			};
			SetEnabled(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return E && !E->IsReadOnly(); }));
			if (Host->IsFunctionEditor()) AddSlot({.Content = Output});
			AddSlot({.Content = Details});
			Details->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return !E || !E->ProfileSettings->bDetailsVisible; }));
			Parameters->AddSlot({.Content = MNew<MLabel>({.Text = "Parameters", .Role = "Heading"})});
			AddSlot({.Content = Parameters});
			Parameters->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return !E || !E->ProfileSettings->bParametersVisible; }));
			Selection.Assign(*this, TAttribute<std::optional<FSelection>>::CreateLambda([this] { return ReadSelection(); }),
				[this](const auto& Next) {
					auto Editor = Owner.lock();
					auto Active = View.lock();
					if (!Next || !Editor || !Active) return;
					const bool Changed = !Previous;
					if (Editor->IsFunctionEditor() && (Changed || Previous->Output != Next->Output))
						RefreshOutput(*Editor);
					if (Changed || Previous->Node != Next->Node || Previous->Root != Next->Root)
						RefreshDetails(*Editor, Active);
					if (Changed) RefreshParameters(*Editor, *Active->EditorGraph);
					Previous = Next;
				});
		}
	};

	auto FMaterialEditor::CreateInspector(const std::shared_ptr<FMaterialGraphCanvas>& Canvas) -> std::shared_ptr<MWidget>
	{
		auto* Base = Cast<DMaterial>(GetWorkingObject());
		ParameterPreview = Base ? std::make_shared<FMaterialParameterPreview>(Base) : nullptr;
		auto Inspector = std::make_shared<MInspector>();
		Inspector->Initialize(std::static_pointer_cast<FMaterialEditor>(shared_from_this()), Canvas);
		return Inspector;
	}
}
