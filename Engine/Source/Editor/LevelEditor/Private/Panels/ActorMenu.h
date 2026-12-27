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
			Filter = std::make_shared<MEditableText>("", MEditableText::FCommit{});
			Filter->SetBubbleUnchangedEscape(true);
			Initial = Filter;
			AddChild(Filter);
			auto List = std::make_shared<MScrollBox>();
			for (const auto& Type : FLevelEditorCommands::ActorTypes({}))
			{
				auto Button = MakeEntry(Type.Label, [Create, Class = Type.Class] { Create(Class); });
				Types.emplace_back(Type.Label, Button);
				List->AddChild(Button);
			}
			AddChild(List, FMonaBoxSize::Fill());
		}

	private:
		auto HasDynamicChildren() const -> bool override { return Filter != nullptr; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const auto Query = Filter->IsEditingText() ? Filter->GetDraft() : std::string_view(Filter->GetText());
			for (const auto& [Name, Button] : Types)
				Button->SetCollapsed(!StringUtils::ContainsInsensitive(Name, Query));
		}

		std::shared_ptr<MEditableText> Filter;
		std::vector<std::pair<std::string, std::shared_ptr<MButton>>> Types;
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
		auto Cancel = MButton::Create("Cancel", [Weak] { if (auto Host = Weak.lock()) Host->Close(); });
		Actions->AddChild(Cancel, FMonaBoxSize::Fill());
		Actions->AddChild(MButton::Create("Delete", [Weak, Confirm = std::move(Confirm)] {
			if (auto Host = Weak.lock())
			{
				Host->Close();
				Confirm();
			}
		}), FMonaBoxSize::Fill());
		Box->AddChild(Actions);
		Layer->Open(Box, Cancel, Background, Restore);
	}
}
