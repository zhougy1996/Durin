#include "Framework/WorkspaceDialogForm.h"

#include "EditorToolbar.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MSeparator.h"

namespace Durin
{
	auto AddDialogFooter(MVerticalBox& Form, const std::shared_ptr<MButton>& Cancel,
		const std::shared_ptr<MButton>& Primary, const std::shared_ptr<MWidget>& Leading) -> void
	{
		Form.AddSlot({.Content = MNew<MSeparator>({}), .Placement = {.Limits = {1, 1}}});
		auto Row = MNew<MHorizontalBox>({});
		if (auto Action = std::dynamic_pointer_cast<MButton>(Leading))
		{
			Row->AddSlot({.Content = Action, .Placement = {.Limits = {88}}});
			Row->AddSlot({.Content = MNew<MSizeBox>({}), .Placement = FMonaBoxSize::Fill()});
		}
		else Row->AddSlot({.Content = Leading ? Leading : MNew<MSizeBox>({}), .Placement = FMonaBoxSize::Fill(),
			.Layout = {.Vertical = EMonaAlign::Center}});
		Row->AddSlot({.Content = Cancel, .Placement = {.Limits = {88}}, .Layout = {.Padding = {8, 0, 0, 0}}});
		if (Primary)
		{
			Primary->SetStyleName("Primary");
			Row->AddSlot({.Content = Primary, .Placement = {.Limits = {88}}, .Layout = {.Padding = {8, 0, 0, 0}}});
		}
		Form.AddSlot({.Content = Row, .Placement = {.Limits = {34}}, .Layout = {.Padding = {16, 10, 16, 10}}});
	}

	auto MWorkspaceDialogForm::Construct(FArguments Args) -> void
	{
		auto& [Owner, Width, Height, Kind] = Args;
		Dialog = Owner;
		auto Header = MNew<MEditorStrip>({.Role = "MenuBar", .SquareCorners = true});
		auto Icon = EEditorIcon::Info;
		switch (Kind)
		{
		case EKind::Warning: Icon = EEditorIcon::Warning; break;
		case EKind::Edit: Icon = EEditorIcon::File; break;
		case EKind::Search: Icon = EEditorIcon::List; break;
		case EKind::Info: break;
		}
		auto Mark = MNew<MEditorIcon>({.Icon = Icon});
		if (Kind == EKind::Warning) Mark->SetStyleName("Alert");
		Header->AddSlot({.Content = Mark, .Layout = {.Padding = {16, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
		auto Title = MNew<MEllipsisLabel>({.Text = Owner->Title, .Role = "Heading"});
		Header->AddSlot({.Content = Title, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 9, 16, 9}}});
		AddSlot({.Content = Header, .Layout = {.Padding = {0, 0, 0, 10}}});
		auto Card = MNew<MSizeBox>({.Width = {.Override = Width}, .Height = {.Override = Height}, .Content = shared_from_this()});
		Owner->Content = Card;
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
