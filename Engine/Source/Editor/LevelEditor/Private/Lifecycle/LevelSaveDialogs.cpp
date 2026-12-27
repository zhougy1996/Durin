#include "Lifecycle/LevelSaveDialogs.h"

#include "DObject/AssetPath.h"
#include "Widgets/MControls.h"
#include "Framework/WorkspaceDialogForm.h"

namespace Durin::LevelEditor
{
	auto FLevelSaveDialog::Create(std::string UnsavedMessage) -> std::shared_ptr<FLevelSaveDialog>
	{
		using EDecision = EUnsavedLevelDialogDecision;
		auto View = std::make_shared<FLevelSaveDialog>();
		const std::weak_ptr<FLevelSaveDialog> Weak = View;
		const bool SaveAs = UnsavedMessage.empty();
		View->Title = SaveAs ? "Save Level As" : "Unsaved Level";
		auto Form = MWorkspaceDialogForm::Create(View, 480.f, 224.f);
		auto Scroll = std::make_shared<MScrollBox>();
		auto Details = std::make_shared<MVerticalBox>();
		if (SaveAs)
		{
			Form->AddChild(std::make_shared<MLabel>("Package path  ·  /Game/Maps/Level"), {}, {.Padding = {12, 0, 12, 4}});
			View->Field = std::make_shared<MEditableText>("", [Weak](const std::string&, EMonaTextCommit Reason) {
				if (auto V = Weak.lock(); V && Reason != EMonaTextCommit::FocusTransfer) V->Decision = EDecision::Save;
				return true;
			});
			View->Field->SetBubbleUnchangedEscape(true);
			Form->AddChild(View->Field, {}, {.Padding = {12, 0, 12, 8}});
		}
		else Details->AddChild(std::make_shared<MWrappedLabel>(std::move(UnsavedMessage)));
		View->Error = std::make_shared<MWrappedLabel>("", &FMonaStyles::ErrorText);
		Details->AddChild(View->Error, {}, {.Padding = {0, 4, 0, 0}});
		Scroll->AddChild(Details);
		Form->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 8}});

		auto Buttons = std::make_shared<MHorizontalBox>();
		auto Button = [&](const char* Text, EDecision Choice) {
			auto Action = MButton::Create(Text, [Weak, Choice] {
				if (auto V = Weak.lock()) V->Decision = Choice;
			});
			Buttons->AddChild(Action, {}, {.Padding = {8, 0, 0, 0}});
			return Action;
		};
		if (!SaveAs) Button("Discard", EDecision::Discard);
		auto Cancel = Button("Cancel", EDecision::Cancel);
		Button("Save", EDecision::Save)->SetStyleRole(&FMonaStyles::Primary);
		Form->AddChild(Buttons, {}, {.Padding = {4, 0, 12, 8}, .Horizontal = EMonaAlign::End});
		View->InitialFocus = Cancel;
		if (SaveAs) View->InitialFocus = View->Field;
		return View;
	}

	auto FLevelSaveDialog::SetError(std::string Message) -> void
	{
		Error->SetText(std::move(Message));
		if (Field)
		{
			RejectedPath = Field->GetText();
			Field->RequestFocus();
		}
	}

	auto FLevelSaveDialog::TakeDecision() -> EUnsavedLevelDialogDecision
	{
		if (Field && !Error->GetText().empty())
		{
			const auto Path = Field->IsEditingText() ? Field->GetDraft() : std::string_view(Field->GetText());
			if (Path != RejectedPath) Error->SetText("");
		}
		return bCancelled ? EUnsavedLevelDialogDecision::Cancel
			: std::exchange(Decision, EUnsavedLevelDialogDecision::None);
	}

	auto FLevelSaveDialog::ReadPath(FPackagePath& Path) -> bool
	{
		if (FPackagePath::TryCreate(Field->GetText(), Path)) return true;
		SetError("Enter a valid package path.");
		return false;
	}
}
