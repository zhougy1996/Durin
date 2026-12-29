#pragma once

#include "CoreMinimal.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/MTreeRow.h"
#include "Workspace/LevelEditorCommands.h"

namespace Durin::LevelEditor
{
	// Shared by the level row and empty space in the scene viewport.
	inline auto AddActorPicker(FMenuBuilder& Menu, std::function<void(TObjectKey<DClass>)> Create) -> void
	{
		Menu.AddSearchWidget("Add Actor");
		Menu.BeginSection("Actors");
		for (const auto& Type : FLevelEditorCommands::ActorTypes({}))
			Menu.AddMenuEntry(Type.Label, {}, {}, {[Create, Class = Type.Class] { Create(Class); }});
		Menu.EndSection();
	}

	inline auto AskDeleteActors(const std::shared_ptr<MModalLayer>& Layer, const std::shared_ptr<MWidget>& Background,
		const std::shared_ptr<MWidget>& Restore, const FOutlinerActorTargets& Targets, std::function<void()> Confirm) -> void
	{
		const auto& Actors = Targets.Actors;
		auto Box = std::make_shared<MVerticalBox>();
		Box->AddChild(std::make_shared<MLabel>(std::format("Delete {} actor(s)?", Actors.size()), &FMonaStyles::Heading));
		auto Names = std::make_shared<MScrollBox>();
		for (size_t I = 0; I < std::min<size_t>(Actors.size(), 5); ++I)
			Names->AddChild(std::make_shared<MLabel>(Actors[I].ResolveObjectPtr()->GetActorLabel()));
		if (Actors.size() > 5) Names->AddChild(std::make_shared<MLabel>(std::format("... and {} more", Actors.size() - 5)));
		Box->AddChild(Names, FMonaBoxSize::Fill());
		Box->AddChild(std::make_shared<MLabel>("This action can be undone."));
		auto Actions = std::make_shared<MHorizontalBox>();
		auto Weak = std::weak_ptr(Layer);
		auto Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak] { if (auto Host = Weak.lock()) Host->Close(); }});
		Actions->AddChild(Cancel, FMonaBoxSize::Fill());
		Actions->AddChild(MNew<MButton>({.Caption = "Delete", .OnClick = [Weak, Confirm = std::move(Confirm)] {
			if (auto Host = Weak.lock())
			{
				Host->Close();
				Confirm();
			}
		}}), FMonaBoxSize::Fill());
		Box->AddChild(Actions);
		Layer->Open(Box, Cancel, Background, Restore);
	}
}
