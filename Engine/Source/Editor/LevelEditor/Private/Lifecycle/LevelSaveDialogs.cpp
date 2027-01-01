#include "Lifecycle/LevelSaveDialogs.h"

#include "DObject/AssetPath.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"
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
		auto Form = MNew<MWorkspaceDialogForm>({View, 480.f, SaveAs ? 224.f : 196.f, SaveAs
			? MWorkspaceDialogForm::EKind::Edit : MWorkspaceDialogForm::EKind::Warning});
		auto Scroll = MNew<MScrollBox>({});
		auto Details = MNew<MVerticalBox>({});
		if (SaveAs)
		{
			Form->AddSlot({.Content = MNew<MLabel>({.Text = "Package path  ·  /Game/Maps/Level", .Role = "Caption"}), .Layout = {.Padding = {16, 0, 16, 4}}});
			View->Field = MNew<MEditableText>({.Text = "", .OnCommit = [Weak](const std::string&, EMonaTextCommit Reason) {
				if (auto V = Weak.lock(); V && Reason != EMonaTextCommit::FocusTransfer) V->Decision = EDecision::Save;
				return true;
			}});
			View->Field->SetOnTextChanged([Weak](std::string_view) {
				if (auto V = Weak.lock()) V->Error->SetText("");
			});
			View->Field->SetBubbleUnchangedEscape(true);
			Form->AddSlot({.Content = View->Field, .Layout = {.Padding = {16, 0, 16, 8}}});
		}
		else Details->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::move(UnsavedMessage)})});
		View->Error = MNew<MWrappedLabel>({.Text = "", .Role = "ErrorText"});
		Details->AddSlot({.Content = View->Error, .Layout = {.Padding = {0, 4, 0, 0}}});
		Scroll->AddSlot({.Content = Details});
		Form->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 0, 16, 8}}});

		auto Action = [Weak](const char* Text, EDecision Choice) {
			return MNew<MButton>({.Caption = Text, .OnClick = [Weak, Choice] {
				if (auto V = Weak.lock()) V->Decision = Choice;
			}});
		};
		View->InitialFocus = View->Field;
		Form->AddActions(Action("Save", EDecision::Save), SaveAs ? nullptr : Action("Discard", EDecision::Discard));
		return View;
	}

	auto FLevelSaveDialog::SetError(std::string Message) -> void
	{
		Error->SetText(std::move(Message));
		if (Field) Field->RequestFocus();
	}

	auto FLevelSaveDialog::TakeDecision() -> EUnsavedLevelDialogDecision
	{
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
