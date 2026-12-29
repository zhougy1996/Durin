#include "PropertyEditor/DetailColumns.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "EditorIcons.h"

namespace Durin::PropertyEditor
{
	auto DetailNameInset(size_t Level, bool HasArrow) -> float
	{
		const float Spacer = HasArrow ? 0.f : EditorIcon(EEditorIcon::Expand).Size.x + DetailArrowGap;
		return DetailArrowInset + DetailIndentStep * Level + Spacer;
	}

	auto MDetailColumns::WithResetSlot(const std::shared_ptr<MWidget>& Value, const std::shared_ptr<MButton>& Reset)
		-> std::shared_ptr<MWidget>
	{
		auto Line = std::make_shared<MHorizontalBox>();
		Line->AddChild(Value, FMonaBoxSize::Fill());
		auto Slot = std::make_shared<MSizeBox>();
		if (Reset) Slot->SetContent(Reset);
		constexpr float Width = ResetWidth;
		Line->AddChild(Slot, {.Limits = {Width, Width}}, {.Vertical = EMonaAlign::Center});
		return Line;
	}

	auto MDetailColumns::SetCells(std::shared_ptr<MWidget> InLabel, const std::shared_ptr<MWidget>& Value, size_t Depth) -> void
	{
		NameInset = DetailNameInset(Depth);
		Label = std::move(InLabel);
		Grid->AddChild(Label);
		Handle = std::make_shared<MDetailColumnHandle>(Size);
		Grid->AddChild(Handle, {1, 0});
		Grid->AddChild(Value);
		Values.push_back(Value);
		ReplaceContent(Grid);
	}

	auto MDetailColumns::SetComponents(const std::shared_ptr<MWidget>& Header, const std::shared_ptr<MVerticalBox>& Body) -> void
	{
		Title = Header;
		Fields = Body;
		Line = std::make_shared<MGridPanel>();
		Line->AddChild(Title, {}, {.Vertical = EMonaAlign::Center});
		Line->AddChild(Fields, {1, 0});
		ReplaceContent(Line);
	}

	auto MDetailColumns::AddComponent(const std::shared_ptr<MWidget>& Control, const std::shared_ptr<MButton>& Reset) -> void
	{
		if (Values.empty()) Fields->AddChild(WithResetSlot(Grid, Reset));
		Grid->AddChild(Control);
		Values.push_back(Control);
	}

	auto MDetailColumns::UpdateChildrenAfterLayout() -> void
	{
		const float Width = GetArrangedGeometry().GetLocalSize().x;
		if (Width > 0 && !Size->bDeferReflow && Arrange(Width)) RequestRevealFocus();
	}

	auto MDetailColumns::Arrange(float Width) -> bool
	{
		bool Stack = Handle && (Width < DetailTwoColumnWidth || Handle->Available(Width) < FDetailColumnSizeData::MinName + FDetailColumnSizeData::MinValue);
		bool Reflow = false;
		if (Line)
		{
			// Keep equal-length vectors aligned as signs, units and edit drafts change.
			constexpr float Cell = 88.f;
			constexpr float MinTitle = 100.f;
			const float Required = Cell * Values.size() + ResetWidth;
			const bool Inline = Width >= MinTitle + Required;
			const float Name = Inline ? std::clamp(Width * Size->NameShare, MinTitle, Width - Required) : 0.f;
			Line->SetColumnFill(0, Inline ? Name : 1.f);
			Line->SetColumnFill(1, Inline ? Width - Name : 1.f);
			if (InlineTitle != Inline)
			{
				InlineTitle = Inline;
				Line->SetSlot(Title, {0, 0, Inline ? 1 : 2}, {.Vertical = EMonaAlign::Center});
				Line->SetSlot(Fields, Inline ? FMonaGridCell{1, 0} : FMonaGridCell{0, 1, 2},
					{.Padding = Inline ? FMonaMargin{} : DetailHorizontalPadding});
				Reflow = true;
			}
			Stack = !Inline && Width < Required + 2 * DetailContentInset;
		}
		if (Label && !Stack)
		{
			const float Share = Handle->Share(Width);
			Grid->SetColumnFill(0, Share);
			Grid->SetColumnFill(2, 1 - Share);
		}
		if (Stacked == Stack && !Reflow) return false;
		Stacked = Stack;
		if (Label)
		{
			Handle->SetCollapsed(Stack);
			Grid->SetSlot(Label, {}, {.Padding = Stack ? DetailHorizontalPadding : FMonaMargin{.Left = NameInset, .Right = 1},
				.Vertical = EMonaAlign::Center});
			if (Stack) Grid->SetColumnFill(0, 1);
		}
		for (int32 I = 0; I < int32(Values.size()); ++I)
		{
			auto Padding = Stack && Label ? DetailSingleColumnPadding : DetailControlPadding;
			if (!Label)
			{
				Grid->SetColumnFill(I, 1);
				// The field row owns the outer inset. Keep only the gaps between adjacent axes.
				if (!*InlineTitle)
				{
					if (Stack || I == 0) Padding.Left = 0;
					if (Stack || I + 1 == int32(Values.size())) Padding.Right = 0;
				}
			}
			Grid->SetSlot(Values[I], Stack ? FMonaGridCell{0, I + (Label ? 1 : 0)} : FMonaGridCell{Label ? 2 : I, 0},
				{.Padding = Padding, .Vertical = EMonaAlign::Center});
		}
		return true;
	}
}
