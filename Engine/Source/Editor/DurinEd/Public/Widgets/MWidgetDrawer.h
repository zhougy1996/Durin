#pragma once

#include "DurinEdAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class FGenericWindow;

	// Escape bubbles here after the focused child declines it, including in a tool window.
	class MWidgetDrawer final : public MVerticalBox
	{
	public:
		explicit MWidgetDrawer(std::function<bool()> InDismiss) : Dismiss(std::move(InDismiss)) {}

	private:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			return {.bHandled = Event.IsCancel() && !Event.bRepeat && Dismiss()};
		}
		std::function<bool()> Dismiss;
	};

	class MDrawerArea final : public MVerticalBox
	{
	public:
		DURINED_API static auto Create(const std::shared_ptr<MOverlay>& Workspace,
			const std::shared_ptr<MWidget>& InStatusBar) -> std::shared_ptr<MDrawerArea>;
		DURINED_API auto OpenDrawer(const std::shared_ptr<MWidgetDrawer>& Content,
			std::function<bool()> CanYield = {}) -> bool;
		DURINED_API auto DismissDrawer(bool RestoreFocus = true) -> bool;
		DURINED_API auto RequestDismiss(const std::shared_ptr<MWidgetDrawer>& Content) -> bool;
		auto IsOpen(const std::shared_ptr<MWidgetDrawer>& Content) const -> bool { return Active && Active == Content; }

	private:
		auto OnFocusChanging(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void override;
		std::shared_ptr<MWidget> StatusBar, Layer;
		std::shared_ptr<MSizeBox> Slot;
		std::shared_ptr<MWidgetDrawer> Active;
		std::function<bool()> CanDismiss;
		std::weak_ptr<MWidget> ReturnTarget;
		std::weak_ptr<FGenericWindow> PreviousWindow;
	};
}
