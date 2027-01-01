#include "Panels/ActorMenu.h"
#include "Engine/Actor.h"
#include "DObject/Class.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/MWidget.h"
#include "Widgets/MonaDeclarativeSyntax.h"
#include "Workspace/LevelEditorCommands.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/MScrollBox.h"

namespace Durin::LevelEditor
{
	auto AddActorPicker(FMenuBuilder& Menu, std::function<void(TObjectKey<DClass>)> Create) -> void
	{
		Menu.AddSearchWidget("Add Actor");
		Menu.BeginSection("Actors");
		for (const auto& Type : FLevelEditorCommands::ActorTypes({}))
			Menu.AddMenuEntry(Type.Label, {}, {}, {[Create, Class = Type.Class] { Create(Class); }});
		Menu.EndSection();
	}

	auto AskDeleteActors(const std::shared_ptr<MModalLayer>& Layer, const std::shared_ptr<MWidget>& Background,
		const std::shared_ptr<MWidget>& Restore, const FOutlinerActorTargets& Targets, std::function<void()> Confirm) -> void
	{
		const auto& Actors = Targets.Actors;
		auto Box = MNew<MVerticalBox>({});
		Box->AddSlot({.Content = MNew<MLabel>({.Text = std::format("Delete {} actor(s)?", Actors.size()), .Role = "Heading"})});
		auto Names = MNew<MScrollBox>({});
		for (size_t I = 0; I < std::min<size_t>(Actors.size(), 5); ++I)
			Names->AddSlot({.Content = MNew<MLabel>({.Text = Actors[I].ResolveObjectPtr()->GetActorLabel()})});
		if (Actors.size() > 5) Names->AddSlot({.Content = MNew<MLabel>({.Text = std::format("... and {} more", Actors.size() - 5)})});
		Box->AddSlot({.Content = Names, .Placement = FMonaBoxSize::Fill()});
		Box->AddSlot({.Content = MNew<MLabel>({.Text = "This action can be undone."})});
		auto Actions = MNew<MHorizontalBox>({});
		auto Weak = std::weak_ptr(Layer);
		auto Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak] { if (auto Host = Weak.lock()) Host->Close(); }});
		Actions->AddSlot({.Content = Cancel, .Placement = FMonaBoxSize::Fill()});
		Actions->AddSlot({.Content = MNew<MButton>({.Caption = "Delete", .OnClick = [Weak, Confirm = std::move(Confirm)] {
			if (auto Host = Weak.lock())
			{
				Host->Close();
				Confirm();
			}
		}}), .Placement = FMonaBoxSize::Fill()});
		Box->AddSlot({.Content = Actions});
		Layer->Open(Box, Cancel, Background, Restore);
	}
}
