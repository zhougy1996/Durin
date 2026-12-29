#pragma once

#include "CoreMinimal.h"
#include "Misc/StringHelper.h"
#include "Widgets/MTreeRow.h"
#include "Workspace/LevelEditorCommands.h"

namespace Durin::LevelEditor
{
	// Shared by the level row and empty space in the scene viewport.
	class MActorMenu final : public MTreeMenu
	{
	public:
		auto AddActorPicker(std::function<void(TObjectKey<DClass>)> Create) -> void
		{
			AddChild(std::make_shared<MLabel>("Add Actor", &FMonaStyles::Heading));
			auto Filter = std::make_shared<MEditableText>("", MEditableText::FCommit{});
			Filter->SetBubbleUnchangedEscape(true);
			Initial = Filter;
			AddChild(Filter);
			auto List = std::make_shared<MScrollBox>();
			std::vector<std::shared_ptr<MButton>> Buttons;
			for (const auto& Type : FLevelEditorCommands::ActorTypes({}))
			{
				auto Button = MakeEntry(Type.Label, [Create, Class = Type.Class] { Create(Class); });
				Buttons.push_back(Button);
				List->AddChild(Button);
			}
			Filter->SetOnTextChanged([Buttons = std::move(Buttons)](std::string_view Query) {
				for (const auto& Button : Buttons)
					Button->SetCollapsed(!StringUtils::ContainsInsensitive(Button->GetCaption(), Query));
			});
			AddChild(List, FMonaBoxSize::Fill());
		}
	};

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
