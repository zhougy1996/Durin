#include "Framework/ContentConfirmation.h"
#include "Application/MonaApplication.h"
#include "CoreGlobals.h"
#include "Widgets/MWindow.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MControls.h"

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
		auto& App = Mona::FMonaApplication::Get();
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
		auto Form = MWorkspaceDialogForm::Create(Dialog, 480.f, 280.f);
		Form->AddChild(std::make_shared<MWrappedLabel>(Reload
			? "Discard unsaved changes and reload from disk?"
			: "Permanently delete the selected content? This cannot be undone.", &FMonaStyles::Alert),
			{}, {.Padding = {12, 0, 12, 8}});
		auto Scroll = std::make_shared<MScrollBox>();
		auto Body = std::make_shared<MVerticalBox>();
		for (auto& Detail : Details)
			Body->AddChild(std::make_shared<MWrappedLabel>(std::move(Detail)), {}, {.Padding = {0, 0, 0, 4}});
		Scroll->AddChild(Body);
		Form->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 8}});
		auto Buttons = std::make_shared<MHorizontalBox>();
		Dialog->InitialFocus = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak = std::weak_ptr(Dialog)] {
			if (auto Prompt = Weak.lock()) Prompt->bCancelled = true;
		}});
		Buttons->AddChild(Dialog->InitialFocus);
		auto Accept = MNew<MButton>({.Caption = Reload ? "Reload" : "Delete", .OnClick = [Weak = std::weak_ptr(Dialog)] {
			if (auto Prompt = Weak.lock()) Prompt->bAccepted = true;
		}});
		Accept->SetStyleRole(&FMonaStyles::Primary);
		Buttons->AddChild(Accept, {}, {.Padding = {8, 0, 0, 0}});
		Form->AddChild(Buttons, {}, {.Padding = {12, 0, 12, 8}, .Horizontal = EMonaAlign::End});
		return Present(Dialog);
	}
}
