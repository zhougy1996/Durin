#include "Framework/WorkspaceDialogForm.h"

#include "EditorToolbar.h"

namespace Durin
{
	auto AddDialogFooter(MVerticalBox& Form, const std::shared_ptr<MButton>& Cancel,
		const std::shared_ptr<MButton>& Primary, const std::shared_ptr<MWidget>& Leading) -> void
	{
		Form.AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
		auto Row = std::make_shared<MHorizontalBox>();
		if (auto Action = std::dynamic_pointer_cast<MButton>(Leading))
		{
			Row->AddChild(Action, {.Limits = {88.f}});
			Row->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
		}
		else Row->AddChild(Leading ? Leading : std::make_shared<MSizeBox>(), FMonaBoxSize::Fill(),
			{.Vertical = EMonaAlign::Center});
		Row->AddChild(Cancel, {.Limits = {88.f}}, {.Padding = {8, 0, 0, 0}});
		if (Primary)
		{
			Primary->SetStyleRole(&FMonaStyles::Primary);
			Row->AddChild(Primary, {.Limits = {88.f}}, {.Padding = {8, 0, 0, 0}});
		}
		Form.AddChild(Row, {.Limits = {34.f}}, {.Padding = {16, 10, 16, 10}});
	}

	auto MWorkspaceDialogForm::Create(const std::shared_ptr<FWorkspaceDialog>& Owner, float Width, float Height,
		EKind Kind) -> std::shared_ptr<MWorkspaceDialogForm>
	{
		auto Form = std::make_shared<MWorkspaceDialogForm>();
		Form->Dialog = Owner;
		auto Header = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar, true);
		auto Icon = EEditorIcon::Info;
		switch (Kind)
		{
		case EKind::Warning: Icon = EEditorIcon::Warning; break;
		case EKind::Edit: Icon = EEditorIcon::File; break;
		case EKind::Search: Icon = EEditorIcon::List; break;
		case EKind::Info: break;
		}
		auto Mark = std::make_shared<MEditorIcon>(Icon);
		if (Kind == EKind::Warning) Mark->SetStyleRole(&FMonaStyles::Alert);
		Header->AddChild(Mark, {}, {.Padding = {16, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		auto Title = std::make_shared<MEllipsisLabel>(Owner->Title, &FMonaStyles::Heading);
		Header->AddChild(Title, FMonaBoxSize::Fill(), {.Padding = {0, 9, 16, 9}});
		Form->AddChild(Header, {}, {.Padding = {0, 0, 0, 10}});
		auto Card = std::make_shared<MSizeBox>();
		Card->SetConstraints({.Override = Width}, {.Override = Height});
		Card->SetContent(Form);
		Owner->Content = Card;
		return Form;
	}

	auto MWorkspaceDialogForm::AddActions(const std::shared_ptr<MButton>& Primary,
		const std::shared_ptr<MWidget>& Leading) -> void
	{
		auto Cancel = MNew<MButton>({.Caption = Primary || Leading ? "Cancel" : "Close", .OnClick = [Weak = Dialog] {
			if (auto Owner = Weak.lock()) Owner->bCancelled = true;
		}});
		if (auto Owner = Dialog.lock(); Owner && !Owner->InitialFocus) Owner->InitialFocus = Cancel;
		AddDialogFooter(*this, Cancel, Primary, Leading);
	}
}
