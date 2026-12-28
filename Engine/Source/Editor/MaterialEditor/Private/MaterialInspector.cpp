#include "FMaterialEditor.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MaterialEditingOperations.h"
#include "MaterialFunctionEditingSession.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Widgets/MaterialControls.h"
#include "Widgets/MaterialNodeDetails.h"

namespace Durin::MaterialEditor
{
	namespace
	{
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
				[Current](FGuid Id) { if (auto C = Current()) C->SelectAndFrame(Id); },
				[Current](auto Error) { if (auto C = Current()) C->ReportError(Error); }, ParameterPreview);
			if (!View.FunctionPath.empty())
				Panel->AddChild(MButton::Create("Open function", [Current, Id = View.Node.Id] {
					if (auto C = Current())
						if (auto* Node = C->ResolveSingleSelectedNode(); Node && Node->GetView().Node.Id == Id) C->OpenNode(*Node);
				}));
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
