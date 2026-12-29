#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Retain the pages but expose just the active slot to layout, input and timers.
	class MWidgetSwitcher final : public MCompoundWidget
	{
	public:
		struct FArguments
		{
			std::vector<MCompoundWidget::FArguments> Slots;
			size_t WidgetIndex = 0;
		};
		auto GetActiveWidgetIndex() const -> size_t { return Index; }
		auto GetActiveWidget() const -> std::shared_ptr<MWidget> { return Pages[Index].Content; }
		auto SetActiveWidgetIndex(size_t Next) -> bool
		{
			if (Next >= Pages.size()) return false;
			if (Next == Index) return true;
			if (!ReplaceContent(Pages[Next].Content, Pages[Next].Layout)) return false;
			Index = Next;
			return true;
		}

	private:
		friend struct FMonaBuilder;
		MWidgetSwitcher() = default;
		auto Construct(FArguments Args) -> bool
		{
			std::unordered_set<MWidget*> Unique;
			for (const auto& Page : Args.Slots)
			{
				if (!Page.Content || Page.Content->GetParent() || Page.Content->IsMounted() || Page.Content->IsWindow()
					|| !Page.Layout.IsValid() || !Unique.insert(Page.Content.get()).second) return false;
			}
			Pages = std::move(Args.Slots);
			return SetActiveWidgetIndex(Args.WidgetIndex);
		}
		std::vector<MCompoundWidget::FArguments> Pages;
		size_t Index = std::numeric_limits<size_t>::max();
	};
}
