#include "PropertyEditor/DetailColumns.h"

namespace Durin::PropertyEditor
{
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

	auto MDetailColumns::SetCells(std::shared_ptr<MWidget> InLabel, const std::shared_ptr<MWidget>& Value) -> void
	{
		Label = std::move(InLabel);
		Grid->AddChild(Label, {}, {.Padding = {9, 0, 1, 0}, .Vertical = EMonaAlign::Center});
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
		constexpr float SidePadding = 2;
		bool Stack = Handle && (Width < 280 || Handle->Available(Width) < FDetailColumnSizeData::MinName + FDetailColumnSizeData::MinValue);
		bool Reflow = false;
		if (Line)
		{
			float Cell = 88.f;
			for (const auto& Value : Values)
				Cell = std::max(Cell, Value->GetCachedDesiredSize().x + 2 * SidePadding);
			const float Required = Cell * Values.size() + ResetWidth;
			const float Name = std::max(100.f, Title->GetCachedDesiredSize().x);
			const bool Inline = Width >= Name + Required;
			Line->SetColumnFill(0, Inline ? Name : 1.f);
			Line->SetColumnFill(1, Inline ? Width - Name : 1.f);
			if (InlineTitle != Inline)
			{
				InlineTitle = Inline;
				Line->SetSlot(Title, {0, 0, Inline ? 1 : 2}, {.Vertical = EMonaAlign::Center});
				Line->SetSlot(Fields, Inline ? FMonaGridCell{1, 0} : FMonaGridCell{0, 1, 2});
				Reflow = true;
			}
			Stack = Width < Required;
		}
		if (Label && !Stack)
		{
			const float Share = Handle->Share(Width);
			Grid->SetColumnFill(0, Share);
			Grid->SetColumnFill(2, 1 - Share);
		}
		if (Stacked == Stack) return Reflow;
		Stacked = Stack;
		if (Label)
		{
			Handle->SetCollapsed(Stack);
			if (Stack) Grid->SetColumnFill(0, 1);
		}
		for (int32 I = 0; I < int32(Values.size()); ++I)
		{
			if (!Label) Grid->SetColumnFill(I, 1);
			Grid->SetSlot(Values[I], Stack ? FMonaGridCell{0, I + (Label ? 1 : 0)} : FMonaGridCell{Label ? 2 : I, 0},
				{.Padding = {SidePadding, 1, SidePadding, 2}, .Vertical = EMonaAlign::Center});
		}
		return true;
	}
}
