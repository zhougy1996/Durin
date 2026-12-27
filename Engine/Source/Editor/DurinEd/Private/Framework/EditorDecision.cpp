#include "Framework/EditorDecision.h"

#include "Application/MonaApplication.h"
#include "CoreGlobals.h"
#include "Editor/EditorWindowPresentation.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MWindow.h"

namespace Durin
{
	auto ShowEditorDecision(std::string Title, std::string Message, std::string Primary, std::string Secondary,
		const std::function<bool(const std::shared_ptr<MWindow>&, const std::shared_ptr<MWidget>&)>& Mount)
		-> EEditorDecision
	{
		if (!Mona::FMonaApplication::IsInitialized()) return EEditorDecision::Cancel;
		auto& App = Mona::FMonaApplication::Get();
		if (!App.CanAddModalWindow()) return EEditorDecision::Cancel;
		auto Parent = App.GetActiveModalWindow();
		if (!Parent) Parent = App.GetActiveTopLevelWindow();
		struct FDecision : FWorkspaceDialog { std::optional<EEditorDecision> Choice; };
		auto Prompt = std::make_shared<FDecision>();
		Prompt->Title = std::move(Title);
		auto Form = MWorkspaceDialogForm::Create(Prompt, 540, 260);
		auto Scroll = std::make_shared<MScrollBox>();
		Scroll->AddChild(std::make_shared<MWrappedLabel>(std::move(Message)));
		Form->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 8}});
		auto Buttons = std::make_shared<MHorizontalBox>();
		auto Add = [&](std::string Label, EEditorDecision Choice) {
			if (Label.empty()) return;
			auto Button = MButton::Create(std::move(Label), [Weak = std::weak_ptr(Prompt), Choice] {
				if (auto P = Weak.lock(); P && !P->Choice) P->Choice = Choice;
			});
			if (Choice == EEditorDecision::Primary) Button->SetStyleRole(&FMonaStyles::Primary);
			if (Choice == EEditorDecision::Cancel) Prompt->InitialFocus = Button;
			Buttons->AddChild(Button, {}, {.Padding = {8, 0, 0, 0}});
		};
		Add("Cancel", EEditorDecision::Cancel);
		Add(std::move(Secondary), EEditorDecision::Secondary);
		Add(std::move(Primary), EEditorDecision::Primary);
		Form->AddChild(Buttons, {}, {.Padding = {12, 0, 12, 10}, .Horizontal = EMonaAlign::End});

		auto Window = std::make_shared<MWindow>();
		Window->SetTitle(Prompt->Title);
		const bool Mounted = Mount ? Mount(Window, Prompt->Content) : MountEditorWindow(Window, Prompt->Content, {540, 260}, {500, 180});
		if (!Mounted) return EEditorDecision::Cancel;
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
