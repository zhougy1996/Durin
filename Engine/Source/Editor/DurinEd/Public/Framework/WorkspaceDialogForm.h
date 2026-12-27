#pragma once

#include "Framework/RetainedWorkspace.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class MWorkspaceDialogForm final : public MVerticalBox
	{
	public:
		static auto Create(const std::shared_ptr<FWorkspaceDialog>& Owner, float Width, float Height)
			-> std::shared_ptr<MWorkspaceDialogForm>
		{
			auto Form = std::make_shared<MWorkspaceDialogForm>();
			Form->Dialog = Owner;
			Form->AddChild(std::make_shared<MLabel>(Owner->Title, &FMonaStyles::Heading), {}, {.Padding = {12, 8, 12, 8}});
			auto Card = std::make_shared<MSizeBox>();
			Card->SetConstraints({.Override = Width}, {.Override = Height});
			Card->SetContent(Form);
			Owner->Content = Card;
			return Form;
		}

	private:
		std::weak_ptr<FWorkspaceDialog> Dialog;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (!Event.IsCancel()) return {};
			if (auto Owner = Dialog.lock()) Owner->bCancelled = true;
			return {true};
		}
	};
}
