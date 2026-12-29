#pragma once

#include "Widgets/MClippingHorizontalBox.h"

namespace Durin
{
	// A menu bar is one switching scope. Focus and the menu stack remain authoritative.
	class MMultiBoxWidget final : public MClippingHorizontalBox
	{
	public:
		auto AddMenu(const std::shared_ptr<SMenuAnchor>& Menu) -> bool { return Register(Menu, false); }
		auto SetOverflow(const std::shared_ptr<SMenuAnchor>& Menu) -> bool { return Register(Menu, true); }

		auto GetFirstMenu() const -> std::shared_ptr<MWidget>
		{
			return GetCommands().empty() ? nullptr : GetCommands().front();
		}

		auto GetOpenMenu() const -> std::shared_ptr<SMenuAnchor>
		{
			auto Anchor = std::dynamic_pointer_cast<SMenuAnchor>(GetFocusedDescendant());
			return Anchor && Anchor->IsOpen() ? Anchor : nullptr;
		}

		MONA_API auto SwitchAdjacent(const SMenuAnchor& From, int Direction) -> bool;

	private:
		using MClippingHorizontalBox::AddCommand;
		auto Register(const std::shared_ptr<SMenuAnchor>& Menu, bool IsOverflow) -> bool
		{
			if (!Menu || !Menu->bCommandMenu || !Menu->HasMenuContent()) return false;
			if (!(IsOverflow ? MClippingHorizontalBox::SetOverflow(Menu) : AddCommand(Menu))) return false;
			Menu->MenuOwner = std::static_pointer_cast<MMultiBoxWidget>(shared_from_this());
			return true;
		}
	};
}
