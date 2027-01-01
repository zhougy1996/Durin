#include "Framework/ContentConfirmation.h"
#include "Framework/Application/SlateApplication.h"
#include "CoreGlobals.h"
#include "Widgets/MWindow.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin
{
	namespace { FContentConfirmation::FPresenter Presenter; }

	FContentConfirmation::FContentConfirmation(FPresenter Present)
	{
		check(!Presenter && Present);
		Presenter = std::move(Present);
	}

	FContentConfirmation::~FContentConfirmation() { Presenter = {}; }

	auto FContentConfirmation::ShowModal(const std::shared_ptr<FPrompt>& Prompt, const std::shared_ptr<MWindow>& Window) -> bool
	{
		auto& App = Mona::FSlateApplication::Get();
		bool Accepted = false;
		auto Parent = App.GetActiveModalWindow();
		if (!Parent) Parent = App.GetActiveTopLevelWindow();
		const bool Opened = App.AddModalWindow(Window, {.Parent = Parent, .InitialFocus = Prompt->InitialFocus, .OnTick = [&] {
			if (!Prompt->bCancelled && !Prompt->bAccepted) return;
			Accepted = !Prompt->bCancelled;
			Window->RequestDestroyWindow();
		}});
		if (!Opened)
		{
			Window->RequestDestroyWindow();
			App.FlushPendingWindowDestroys();
		}
		return Opened && Accepted && !IsEngineExitRequested();
	}

	auto FContentConfirmation::Confirm(EAction Action, std::vector<std::string> Details) -> bool
	{
		const auto Present = Presenter;
		if (!Present || Details.empty()) return false;
		const bool Reload = Action == EAction::Reload;
		auto Dialog = std::make_shared<FPrompt>();
		Dialog->Title = Reload ? "Reload Packages" : "Delete Content";
		auto Form = MNew<MWorkspaceDialogForm>({Dialog, 480.f, 280.f, MWorkspaceDialogForm::EKind::Warning});
		Form->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Reload
			? "Discard unsaved changes and reload from disk?"
			: "Delete the selected content?\nThis action cannot be undone.", .Role = "Alert"}), .Layout = {.Padding = {16, 0, 16, 8}}});
		auto Scroll = MNew<MScrollBox>({});
		auto Body = MNew<MVerticalBox>({});
		for (auto& Detail : Details)
			Body->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::move(Detail)}), .Layout = {.Padding = {0, 0, 0, 4}}});
		Scroll->AddSlot({.Content = Body});
		Form->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 0, 16, 8}}});
		auto Accept = MNew<MButton>({.Caption = Reload ? "Reload" : "Delete", .OnClick = [Weak = std::weak_ptr(Dialog)] {
			if (auto Prompt = Weak.lock()) Prompt->bAccepted = true;
		}});
		Form->AddActions(Accept);
		return Present(Dialog);
	}
}
