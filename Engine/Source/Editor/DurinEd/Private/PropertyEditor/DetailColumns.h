#pragma once

#include "Widgets/MWidget.h"

namespace Durin::PropertyEditor
{
	// Reflow existing controls in place so a width change preserves capture, drafts and focus.
	struct FDetailColumns
	{
		std::shared_ptr<MGridPanel> Grid = std::make_shared<MGridPanel>();
		std::shared_ptr<MWidget> Label;
		std::vector<std::shared_ptr<MWidget>> Values;

		auto Add(const std::shared_ptr<MWidget>& Control) -> void
		{
			Grid->AddChild(Control);
			Values.push_back(Control);
		}

		auto Arrange(float Width) -> bool
		{
			constexpr float SidePadding = 2;
			// Equal columns must fit the widest caption, formatted value, units and reset action.
			const bool Stack = Label ? Width < 280 : std::ranges::any_of(Values, [Width, this](const auto& Value) {
				return Width < Values.size() * std::max(116.f, Value->GetCachedDesiredSize().x + 2 * SidePadding);
			});
			if (Stacked == Stack) return false;
			Stacked = Stack;
			Grid->SetColumnFill(0, 1);
			if (Label)
			{
				Grid->SetSlot(Label, {}, {.Padding = {6, 0, 4, 0}, .Vertical = EMonaAlign::Center});
				Grid->SetColumnFill(1, 2);
			}
			for (int32 I = 0; I < int32(Values.size()); ++I)
			{
				const int32 Index = I + (Label ? 1 : 0);
				if (!Label) Grid->SetColumnFill(I, 1);
				Grid->SetSlot(Values[I], Stack ? FMonaGridCell{0, Index} : FMonaGridCell{Index, 0},
					{.Padding = {SidePadding, 1, SidePadding, 1}, .Vertical = EMonaAlign::Center});
			}
			return true;
		}

	private:
		std::optional<bool> Stacked;
	};
}
