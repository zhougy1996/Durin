#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"

#include "Docking/MTabButton.h"
#include "Styling/MonaCoreStyle.h"

namespace Durin
{
	// A tab and its independent close target move as one child of the well.
	class MTab : public MHorizontalBox
	{
	public:
		std::shared_ptr<MTabButton> Button;
		size_t Index = 0;

		auto SetForeground(bool Value) -> void
		{
			Button->SetForeground(Value);
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

	protected:
		auto SetButtons(std::shared_ptr<MTabButton> Select, const std::shared_ptr<MTabCloseButton>& Close,
			FMonaBoxSize Size = {}) -> void
		{
			Button = std::move(Select);
			AddSlot({.Content = Button, .Placement = Size});
			if (Close)
			{
				Close->Tab = Button;
				AddSlot({.Content = Close, .Layout = {.Padding = {0, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
			}
		}

	private:
		auto OnHoverChanged(bool) -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (!Button->IsForeground() || !Button->Stack.expired()) return;
			// Join the full document tab, including its close target, to the toolbar.
			const auto& Fill = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("ToolBar");
			Clip.Max.y = std::min(Clip.Max.y, Bounds.Max.y);
			Bounds.Max.y += Fill.Shape.Radius;
			Fill.Paint(Out, Bounds, Clip);
		}
	};

	// The owner decides which tabs exist and supplies their order. A foreground
	// change never edits the child list or assumes ownership of the body.
	template<class TabType, class Panel = MHorizontalBox>
	class TTabWell : public Panel
	{
	public:
		using Panel::Panel;
		using FTab = std::shared_ptr<TabType>;
		auto GetTabs() const -> const std::vector<FTab>& { return Tabs; }
		auto GetForegroundTab() const -> const FTab& { return Foreground; }
		auto FindTab(const auto& Key) const -> FTab
		{
			const auto It = std::ranges::find(Tabs, Key, &TabType::Key);
			return It == Tabs.end() ? nullptr : *It;
		}

		// Prepare detached additions without disturbing the live well. Docking
		// can still reject the edit before SetTabs publishes the new order.
		template<class Range, class Factory, class Projection = std::identity>
		auto PrepareTabs(const Range& Items, Factory Create, Projection KeyOf = {}) const -> std::vector<FTab>
		{
			std::unordered_map<decltype(TabType::Key), FTab, typename TabType::FKeyHash> Previous;
			for (const auto& Tab : Tabs) Previous.emplace(Tab->Key, Tab);
			std::vector<FTab> Next;
			Next.reserve(Items.size());
			for (const auto& Item : Items)
			{
				auto Existing = Previous.extract(KeyOf(Item));
				auto Tab = Existing ? std::move(Existing.mapped()) : Create(Item);
				if (!Tab) return {};
				Next.push_back(std::move(Tab));
			}
			return Next;
		}

		// Report focus loss so each owner can choose the appropriate destination.
		auto SetTabs(std::vector<FTab> Next, const std::shared_ptr<MWidget>& Trailing = {}) -> bool
		{
			if (Tabs == Next) return false;
			bool LostFocus = false;
			for (size_t I = 0; I < Next.size(); ++I) Next[I]->Index = I;
			for (const auto& Tab : Tabs)
			{
				if (Tab->Index < Next.size() && Next[Tab->Index] == Tab) continue;
				LostFocus |= Tab->HasFocusWithin();
				if (Tab == Foreground) BringTabToFront(nullptr);
				this->RemoveChild(Tab);
			}
			for (const auto& Tab : Next)
				if (!Tab->GetParent()) this->AddSlot({.Content = Tab});
			Tabs = std::move(Next);
			std::vector<std::shared_ptr<MWidget>> Order(Tabs.begin(), Tabs.end());
			if (Trailing) Order.push_back(Trailing);
			this->SetChildOrder(std::move(Order));
			return LostFocus;
		}

		auto BringTabToFront(FTab Next) -> void
		{
			if (Next == Foreground) return;
			if (Foreground) Foreground->SetForeground(false);
			Foreground = std::move(Next);
			if (Foreground) Foreground->SetForeground(true);
		}

	protected:
		std::vector<FTab> Tabs;
		FTab Foreground;
	};
}
