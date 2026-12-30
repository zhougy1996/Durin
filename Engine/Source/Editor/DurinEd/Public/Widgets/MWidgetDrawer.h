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
		struct FArguments { std::function<bool()> OnDismiss; };
		auto Construct(FArguments Args) -> void { Dismiss = std::move(Args.OnDismiss); }

	private:
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			return Event.IsCancel() && !Event.bRepeat && Dismiss() ? FMonaReply::Handled() : FMonaReply::Unhandled();
		}
		std::function<bool()> Dismiss;
	};

	class MDrawerArea final : public MVerticalBox
	{
	public:
		struct FArguments { std::shared_ptr<MOverlay> Workspace; std::shared_ptr<MWidget> StatusBar; };
		DURINED_API auto Construct(FArguments Args) -> void;
		DURINED_API auto OpenDrawer(const std::shared_ptr<MWidgetDrawer>& Content,
			std::function<bool()> CanYield = {}) -> bool;
		DURINED_API auto DismissDrawer(bool RestoreFocus = true) -> bool;
		DURINED_API auto RequestDismiss(const std::shared_ptr<MWidgetDrawer>& Content) -> bool;
		auto IsOpen(const std::shared_ptr<MWidgetDrawer>& Content) const -> bool { return Active && Active == Content; }

	private:
		DURINED_API auto OnFocusChanging(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void override;
		std::shared_ptr<MWidget> StatusBar, Layer;
		std::shared_ptr<MSizeBox> Slot;
		std::shared_ptr<MWidgetDrawer> Active;
		std::function<bool()> CanDismiss;
		std::weak_ptr<MWidget> ReturnTarget;
		std::weak_ptr<FGenericWindow> PreviousWindow;
	};
}
