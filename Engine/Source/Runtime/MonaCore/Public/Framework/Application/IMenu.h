#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class MWidget;
	class MWindow;

	enum class EPopupMethod : uint8 { CreateNewWindow, UseCurrentWindow };
	enum class EShouldThrottle : uint8 { No, Yes };

	struct FPopupTransitionEffect
	{
		enum ESlideDirection { None, ComboButton, TopMenu, SubMenu, TypeInPopup, ContextMenu };
		FPopupTransitionEffect(ESlideDirection Direction) : SlideDirection(Direction) {}
		ESlideDirection SlideDirection;
	};

	class IMenu
	{
	public:
		using FOnMenuDismissed = TMulticastDelegate<void(std::shared_ptr<IMenu>)>;
		virtual ~IMenu() = default;
		virtual auto GetPopupMethod() const -> EPopupMethod = 0;
		virtual auto GetParentWindow() const -> std::shared_ptr<MWindow> = 0;
		virtual auto GetOwnedWindow() const -> std::shared_ptr<MWindow> = 0;
		virtual auto GetContent() const -> std::shared_ptr<MWidget> = 0;
		virtual auto GetOnMenuDismissed() -> FOnMenuDismissed& = 0;
		virtual auto UsingApplicationMenuStack() const -> bool = 0;
		virtual auto Dismiss() -> void = 0;
	};

	class IMenuHost
	{
	public:
		virtual ~IMenuHost() = default;
		virtual auto GetMenuWindow() const -> std::shared_ptr<MWindow> = 0;
		virtual auto OnMenuDismissed() -> void = 0;
		virtual auto UsingApplicationMenuStack() const -> bool = 0;
		bool bShowMenuBackground = true;
	};
}
