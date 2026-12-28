#pragma once

#include "CoreMinimal.h"
#include "Application/MonaUICommandList.h"
#include "EditorIcons.h"
#include "Widgets/MIconButton.h"

namespace Durin
{
	class MEditorIcon final : public TMonaStyled<MImage, &FMonaStyles::Label>
	{
	public:
		explicit MEditorIcon(EEditorIcon Id) : Icon(Id) { InitializeStyle({}); }

	private:
		EEditorIcon Icon;
		auto ApplyStyle(const FMonaLabelStyle& Style) -> void override
		{
			SetBrush(EditorIcon(Icon, Style.Text.Foreground));
		}
	};

	class MEditorFieldHint final : public MLabel
	{
	public:
		explicit MEditorFieldHint(std::string Text) : MLabel(std::move(Text), &FMonaStyles::Caption) {}
		auto IsSelfHitTestVisible() const -> bool override { return false; }
	};

	class MEditorStrip final : public TMonaStyled<MHorizontalBox, &FMonaStyles::MenuBar>
	{
	public:
		explicit MEditorStrip(FMonaBrush FMonaStyles::* Role) { SetStyleRole(Role); }
	private:
		FMonaBrush Brush;
		auto ApplyStyle(const FMonaBrush& Value) -> void override
		{
			if (Brush == Value) return;
			Brush = Value;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip);
		}
	};

	struct FEditorToolAction
	{
		std::function<FMonaMenuEntry()> Query;
		std::function<void()> Execute;

		static auto QueryCommand(const FMonaUICommandList* List, const FMonaUICommand& Command) -> FMonaMenuEntry
		{
			if (!Command) return {"Unavailable", {}, false};
			const auto State = List ? List->QueryActionState(Command) : FMonaUIActionState{};
			return {Command->GetLabel(State.bChecked), Command->ActiveChord.ToString(), State.bEnabled, State.bChecked};
		}
	};

	class MEditorTool final : public MIconButton
	{
	public:
		MEditorTool(FEditorToolAction Entry, EEditorIcon InIcon, EEditorIcon InChecked)
			: MIconButton(std::move(Entry.Execute)), Query(std::move(Entry.Query)), Icon(InIcon), CheckedIcon(InChecked) {}
		using MIconButton::Initialize;
		auto Refresh(bool Compact, bool AllowExecution = true, std::string_view Hint = {}) -> void
		{
			auto State = Query();
			SetToolTipText(Hint.empty() ? std::string_view(State.Label) : Hint, State.Shortcut);
			const auto Next = State.bChecked ? CheckedIcon : Icon;
			const bool Enabled = AllowExecution && State.bEnabled;
			if (Artwork != Next || IsEnabled() != Enabled)
			{
				Artwork = Next;
				SetEnabled(Enabled);
				SetIcon(Next == EEditorIcon::Count ? FMonaBrush{} : EditorIcon(Next));
			}
			if (GetCaption() != State.Label) SetName(FName(State.Label));
			SetCaption(std::move(State.Label), Compact);
			SetChecked(State.bChecked);
		}
	private:
		std::function<FMonaMenuEntry()> Query;
		EEditorIcon Icon, CheckedIcon, Artwork = EEditorIcon::Count;
	};
}
