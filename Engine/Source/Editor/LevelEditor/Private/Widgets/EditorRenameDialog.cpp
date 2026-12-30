#include "Widgets/EditorRenameDialog.h"

#include "Widgets/MControls.h"
#include "Framework/WorkspaceDialogForm.h"

namespace Durin::LevelEditor
{
	class MNameField final : public MTextEntry
	{
	public:
		explicit MNameField(const std::string& Name) : MTextEntry(Name, {}) {}
		bool bSubmitted = false;

		auto Retry() -> void
		{
			RequestFocus();
			BeginText(GetText(), true);
		}

	private:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.IsCancel()) return {};
			if (Event.Type == EMonaInput::FocusReceived || Event.Type == EMonaInput::Down)
				BeginText(GetText(), true);
			if (Event.IsSubmit()) bSubmitted = true;
			return MTextEntry::OnInput(Event);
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
		View->Field = std::make_shared<MNameField>(*Name);
		View->InitialFocus = View->Field;
		View->Error = MNew<MWrappedLabel>({.Text = "", .Role = &FMonaStyles::ErrorText});
		auto Form = MWorkspaceDialogForm::Create(View, 440.f, 224.f, MWorkspaceDialogForm::EKind::Edit);
		Form->AddChild(MNew<MEllipsisLabel>({.Text = "Current name: " + *Name, .Role = &FMonaStyles::Caption}), {}, {.Padding = {16, 0, 16, 4}});
		Form->AddChild(View->Field, {}, {.Padding = {16, 0, 16, 8}});
		auto Scroll = MNew<MScrollBox>({});
		Scroll->AddChild(View->Error);
		Form->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {16, 0, 16, 8}});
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
