#pragma once

#include "CoreMinimal.h"
#include "EditorIcons.h"
#include "Widgets/MControls.h"

namespace Durin
{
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
	};

	class MEditorTool final : public TMonaStyled<MPressable, &FMonaStyles::Tool>
	{
	public:
		MEditorTool(FEditorToolAction InEntry, EEditorIcon InIcon, EEditorIcon InChecked)
			: Entry(std::move(InEntry)), Icon(InIcon), CheckedIcon(InChecked) {}
		auto Initialize(FMonaLabelStyle FMonaStyles::* TextRole = nullptr, float Gap = 4) -> void
		{
			LabelRole = TextRole;
			Row->AddChild(Image, {}, {.Vertical = EMonaAlign::Center});
			Row->AddChild(Label, {}, {.Padding = {.Left = Gap}, .Vertical = EMonaAlign::Center});
			InitializeStyle({});
		}
		auto Refresh(bool Compact, bool AllowExecution = true, std::string_view Hint = {}) -> void
		{
			const auto State = Entry.Query();
			SetToolTipText(Hint.empty() ? std::string_view(State.Label) : Hint, State.Shortcut);
			const auto Next = State.bChecked ? CheckedIcon : Icon;
			Label->SetCollapsed(Compact && Next != EEditorIcon::Count);
			Image->SetCollapsed(Next == EEditorIcon::Count);
			if (State.Label != Label->GetText())
			{
				SetName(FName(State.Label));
				Label->SetText(State.Label);
			}
			const bool Enabled = AllowExecution && State.bEnabled;
			if (Artwork != Next || IsEnabled() != Enabled)
			{
				Artwork = Next;
				SetEnabled(Enabled);
				OnStyleChanged();
			}
			SetStyleRole(State.bChecked ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		}
	private:
		FMonaLabelStyle FMonaStyles::* LabelRole = nullptr;
		FEditorToolAction Entry;
		EEditorIcon Icon, CheckedIcon, Artwork = EEditorIcon::Count;
		std::shared_ptr<MHorizontalBox> Row = std::make_shared<MHorizontalBox>();
		std::shared_ptr<MImage> Image = std::make_shared<MImage>();
		std::shared_ptr<MLabel> Label = std::make_shared<MLabel>("");
		auto Activate(EMonaInputSource) -> void override { Entry.Execute(); }
		auto ApplyStyle(const FMonaButtonStyle& Style) -> void override
		{
			ApplyFrame(Style.Frame);
			auto Text = LabelRole ? FMonaStyleSet::Resolve(GetStyleSet()).*LabelRole : Style.Label;
			const auto Padding = Text.TakePadding();
			Label->SetStyle(Text);
			if (Artwork != EEditorIcon::Count)
				Image->SetBrush(EditorIcon(Artwork, IsEnabled() ? Text.Text.Foreground : Text.Disabled));
			SetContent(Row, {.Padding = Padding, .Vertical = EMonaAlign::Center});
		}
	};
}
