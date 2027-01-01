#pragma once

#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	// Auto-sized commands in priority order. The final menu provides an alternate
	// route to commands that no longer fit. Each command keeps its own enablement.
	class MClippingHorizontalBox : public MHorizontalBox
	{
	public:
		auto AddCommand(const std::shared_ptr<MWidget>& Child, FMonaSlot Layout = {}) -> bool
		{
			auto Slot = MNew<MSizeBox>({});
			if (Overflow || !Slot->SetContent(Child, Layout) || !AddSlot({.Content = Slot})) return false;
			Commands.push_back(Child);
			return true;
		}
		auto SetOverflow(const std::shared_ptr<SMenuAnchor>& Menu, bool StretchLastCommand = false) -> bool
		{
			if (!Menu || !AddCommand(Menu, {.Vertical = EMonaAlign::Center})) return false;
			Overflow = Menu;
			bStretchLast = StretchLastCommand;
			return true;
		}

	protected:
		auto GetCommands() const -> const std::vector<std::shared_ptr<MWidget>>& { return Commands; }

	private:
		using MHorizontalBox::AddSlot;
		using MHorizontalBox::RemoveChild;
		auto ComputeDesiredSize() const -> FVector2f override
		{
			auto Desired = MHorizontalBox::ComputeDesiredSize();
			if (Overflow) Desired.x = std::max(0.f, Desired.x - Overflow->GetCachedDesiredSize().x);
			return Desired;
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			if (!Overflow) return MHorizontalBox::OnArrangeChildren(Bounds, Arrange);
			const bool Clipped = GetCachedDesiredSize().x > Bounds.Max.x - Bounds.Min.x;
			const float Limit = Bounds.Max.x - (Clipped ? Overflow->GetCachedDesiredSize().x : 0.f);
			const auto& Slots = GetChildren();
			for (size_t I = 0; I + 1 < Slots.Num(); ++I)
			{
				const auto End = Bounds.Min.x + Slots.GetChildAt(I)->GetCachedDesiredSize().x;
				if (Clipped && End > Limit) break;
				Bounds.Max.x = !Clipped && bStretchLast && I + 2 == Slots.Num() ? Limit : End;
				Arrange(*Slots.GetChildAt(I), Bounds);
				Bounds.Min.x = End;
			}
			if (Clipped)
			{
				Bounds.Max.x = Bounds.Min.x + Overflow->GetCachedDesiredSize().x;
				Arrange(*Slots.GetChildAt(Slots.Num() - 1), Bounds);
			}
		}
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			// Sequential navigation includes offscreen scroll content. Gate the
			// unarranged wrappers without changing command state or measurement.
			bool Restore = false;
			bool Changed = false;
			std::shared_ptr<MWidget> Destination;
			for (size_t I = 0; I < Commands.size(); ++I)
			{
				auto& Slot = GetChildren().GetChildAt(I);
				const bool Visible = Slot->GetArrangedGeometry().IsArranged();
				Changed |= Slot->IsEnabled() != Visible;
				Restore |= !Visible && Slot->HasFocusWithin();
				Slot->SetEnabled(Visible);
				if (Visible && Commands[I]->IsEnabled() && !Commands[I]->IsCollapsed()) Destination = Commands[I];
			}
			// An open overflow menu is a snapshot of the previous visible prefix.
			if (Changed && Overflow) Overflow->DismissPopup();
			if (Restore && Destination) Destination->RequestFocus();
		}
		std::vector<std::shared_ptr<MWidget>> Commands;
		std::shared_ptr<SMenuAnchor> Overflow;
		bool bStretchLast = false;
	};
}
