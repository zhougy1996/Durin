#include "Framework/WorkspaceDialogForm.h"

#include "EditorToolbar.h"

namespace Durin
{
	auto AddDialogFooter(MVerticalBox& Form, const std::shared_ptr<MButton>& Cancel,
		const std::shared_ptr<MButton>& Primary, const std::shared_ptr<MWidget>& Leading) -> void
	{
		Form.AddChild(MNew<MSeparator>({}), {.Limits = {1, 1}});
		auto Row = MNew<MHorizontalBox>({});
		if (auto Action = std::dynamic_pointer_cast<MButton>(Leading))
		{
			Row->AddChild(Action, {.Limits = {88}});
			Row->AddChild(MNew<MSizeBox>({}), FMonaBoxSize::Fill());
		}
		else Row->AddChild(Leading ? Leading : MNew<MSizeBox>({}), FMonaBoxSize::Fill(),
			{.Vertical = EMonaAlign::Center});
		Row->AddChild(Cancel, {.Limits = {88}}, {.Padding = {8, 0, 0, 0}});
		if (Primary)
		{
			Primary->SetStyleRole(&FMonaStyles::Primary);
			Row->AddChild(Primary, {.Limits = {88}}, {.Padding = {8, 0, 0, 0}});
		}
		Form.AddChild(Row, {.Limits = {34}}, {.Padding = {16, 10, 16, 10}});
	}

	auto MWorkspaceDialogForm::Create(const std::shared_ptr<FWorkspaceDialog>& Owner, float Width, float Height,
		EKind Kind) -> std::shared_ptr<MWorkspaceDialogForm>
	{
		auto Form = std::make_shared<MWorkspaceDialogForm>();
		Form->Dialog = Owner;
		auto Header = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar, .SquareCorners = true});
		auto Icon = EEditorIcon::Info;
		switch (Kind)
		{
		case EKind::Warning: Icon = EEditorIcon::Warning; break;
		case EKind::Edit: Icon = EEditorIcon::File; break;
		case EKind::Search: Icon = EEditorIcon::List; break;
		case EKind::Info: break;
		}
		auto Mark = MNew<MEditorIcon>({.Icon = Icon});
		if (Kind == EKind::Warning) Mark->SetStyleRole(&FMonaStyles::Alert);
		Header->AddChild(Mark, {}, {.Padding = {16, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		auto Title = MNew<MEllipsisLabel>({.Text = Owner->Title, .Role = &FMonaStyles::Heading});
		Header->AddChild(Title, FMonaBoxSize::Fill(), {.Padding = {0, 9, 16, 9}});
		Form->AddChild(Header, {}, {.Padding = {0, 0, 0, 10}});
		auto Card = MNew<MSizeBox>({.Width = {.Override = Width}, .Height = {.Override = Height}, .Content = Form});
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
