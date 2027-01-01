#include "Widgets/EditorRenameDialog.h"

#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"
#include "Framework/WorkspaceDialogForm.h"

namespace Durin::LevelEditor
{
	class MNameField final : public MTextEntry
	{
	public:
		struct FArguments { std::string Text; };
		auto Construct(FArguments Args) -> void { MTextEntry::Construct(std::move(Args.Text), {}); }
		bool bSubmitted = false;

		auto Retry() -> void
		{
			RequestFocus();
			BeginText(GetText(), true);
		}

	private:
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (Event.IsCancel()) return FMonaReply::Unhandled();
			if (Event.IsSubmit()) bSubmitted = true;
			return MTextEntry::OnKeyDown(Geometry, Event);
		}

		auto OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply override
		{
			BeginText(GetText(), true);
			return MTextEntry::OnFocusReceived(Geometry, Event);
		}

		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			BeginText(GetText(), true);
			return MTextEntry::OnMouseButtonDown(Geometry, Event);
		}

		auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
		{
			SetText(Text);
			return true;
		}
	};

	auto FEditorRenameDialog::Open(FLevelEditorContext& Context, FLevelRenameTarget Target) -> bool
	{
		if (Context.RenameDialog) return false;
		auto Name = Target.CurrentName(Context);
		if (!Name) return false;

		auto View = std::make_shared<FEditorRenameDialog>();
		View->Title = Target.Title();
		View->Target = Target;
		View->Original = *Name;
		View->Field = MNew<MNameField>({*Name});
		View->InitialFocus = View->Field;
		View->Error = MNew<MWrappedLabel>({.Text = "", .Role = "ErrorText"});
		auto Form = MNew<MWorkspaceDialogForm>({View, 440.f, 224.f, MWorkspaceDialogForm::EKind::Edit});
		Form->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = "Current name: " + *Name, .Role = "Caption"}), .Layout = {.Padding = {16, 0, 16, 4}}});
		Form->AddSlot({.Content = View->Field, .Layout = {.Padding = {16, 0, 16, 8}}});
		auto Scroll = MNew<MScrollBox>({});
		Scroll->AddSlot({.Content = View->Error});
		Form->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 0, 16, 8}}});
		auto Rename = MNew<MButton>({.Caption = "Rename", .OnClick = [Field = View->Field] { Field->bSubmitted = true; }});
		Form->AddActions(Rename);
		Context.RenameDialog = std::move(View);
		return true;
	}

	auto FEditorRenameDialog::Update(FLevelEditorContext& Context, const FLevelEditorCommands& Commands) -> void
	{
		auto View = Context.RenameDialog;
		if (!View) return;
		if (View->bCancelled || View->Target.CurrentName(Context) != View->Original)
		{
			Context.RenameDialog.reset();
			return;
		}
		auto& Field = *View->Field;
		if (Field.IsEditingText() && Field.GetDraft() != Field.GetText() && !View->Error->GetText().empty())
			View->Error->SetText("");
		if (!std::exchange(Field.bSubmitted, false)) return;
		auto Error = Commands.CommitRename(Context, View->Target, Field.GetText());
		if (Error.empty()) Context.RenameDialog.reset();
		else
		{
			View->Error->SetText(std::move(Error));
			Field.Retry();
		}
	}
}
