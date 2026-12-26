#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Escape bubbles here only after the focused child declines it. The host
	// commits dismissal at its next layout boundary, never in input dispatch.
	class MWidgetDrawer final : public MVerticalBox
	{
	public:
		explicit MWidgetDrawer(std::function<bool()> InDismiss) : Dismiss(std::move(InDismiss)) {}
		auto RememberFocus(const MWidget& Host) -> void
		{
			if (auto Target = Host.GetFocusedDescendant()) Previous = Target;
		}
		auto RestoreFocus(const MWidget& Host) -> bool
		{
			auto Target = Previous.lock();
			Previous.reset();
			if (!Target || !Host.ContainsWidget(Target) || !Target->IsEffectivelyEnabled()) return false;
			Target->RequestFocus();
			return Target->HasFocus();
		}
		auto ClearReturnFocus() -> void { Previous.reset(); }

	private:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			return {.bHandled = Event.IsCancel() && !Event.bRepeat && Dismiss()};
		}
		std::function<bool()> Dismiss;
		std::weak_ptr<MWidget> Previous;
	};
}
