#include "Framework/EditorDecision.h"

#include "Framework/Application/SlateApplication.h"
#include "CoreGlobals.h"
#include "Editor/EditorWindowPresentation.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MWindow.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin
{
	auto ShowEditorDecision(std::string Title, std::string Message, std::string Primary, std::string Secondary)
		-> EEditorDecision
	{
		if (!Mona::FSlateApplication::IsInitialized()) return EEditorDecision::Cancel;
		auto& App = Mona::FSlateApplication::Get();
		if (!App.CanAddModalWindow()) return EEditorDecision::Cancel;
		auto Parent = App.GetActiveModalWindow();
		if (!Parent) Parent = App.GetActiveTopLevelWindow();
		struct FDecision : FWorkspaceDialog { std::optional<EEditorDecision> Choice; };
		auto Prompt = std::make_shared<FDecision>();
		Prompt->Title = std::move(Title);
		auto Form = MNew<MWorkspaceDialogForm>({Prompt, 540, 260, Secondary.empty()
			? MWorkspaceDialogForm::EKind::Info : MWorkspaceDialogForm::EKind::Warning});
		auto Scroll = MNew<MScrollBox>({});
		Scroll->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::move(Message)})});
		Form->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 0, 16, 10}}});
		auto Action = [Weak = std::weak_ptr(Prompt)](std::string Label, EEditorDecision Choice) -> std::shared_ptr<MButton> {
			if (Label.empty()) return {};
			return MNew<MButton>({.Caption = std::move(Label), .OnClick = [Weak, Choice] {
				if (auto P = Weak.lock(); P && !P->Choice) P->Choice = Choice;
			}});
		};
		Form->AddActions(Action(std::move(Primary), EEditorDecision::Primary),
			Action(std::move(Secondary), EEditorDecision::Secondary));

		auto Window = MNew<MWindow>({});
		Window->SetTitle(Prompt->Title);
		if (!MountEditorWindow(Window, Prompt->Content, {540, 260}, {500, 180})) return EEditorDecision::Cancel;
		auto Result = EEditorDecision::Cancel;
		if (!App.AddModalWindow(Window, {.Parent = Parent, .InitialFocus = Prompt->InitialFocus, .OnTick = [&] {
			if (!Prompt->bCancelled && !Prompt->Choice) return;
			if (!Prompt->bCancelled) Result = *Prompt->Choice;
			Window->RequestDestroyWindow();
		}}))
		{
			Window->RequestDestroyWindow();
			App.FlushPendingWindowDestroys();
		}
		return IsEngineExitRequested() ? EEditorDecision::Cancel : Result;
	}
}
