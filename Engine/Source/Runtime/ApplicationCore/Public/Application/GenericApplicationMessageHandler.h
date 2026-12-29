#pragma once

#include "CoreMinimal.h"

#include "ApplicationCoreAPI.h"
#include "Input/InputCoreTypes.h"

namespace Durin
{
	class FGenericWindow;
	class ITextInputMethodContext;

	// Receives normalized platform-window and input events from ApplicationCore.
	class FGenericApplicationMessageHandler
	{
	public:
		virtual ~FGenericApplicationMessageHandler() = default;

		virtual auto OnWindowCloseRequested(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void {};

		virtual auto OnWindowMaximized(const std::shared_ptr<FGenericWindow>& Window, bool bMaximized) -> void {}

		virtual auto OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void {};

		virtual auto OnWindowViewportResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void {};

		virtual auto OnWindowFocus(const std::shared_ptr<FGenericWindow>& InPlatformWindow, bool bFocused) -> void {}
		virtual auto OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool { return false; }
		virtual auto OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool { return false; }
		virtual auto GetTextInputContext(const std::shared_ptr<FGenericWindow>& Window) -> std::shared_ptr<ITextInputMethodContext> { return {}; }
		virtual auto OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool { return false; }

		virtual auto OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, FVector2d CursorPos) -> bool { return false; }
		virtual auto OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void {}
		virtual auto OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void {}
		virtual auto OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void {}
		virtual auto OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods = EKeyModFlags::None) -> bool { return false; }
		virtual auto OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool { return false; }
		virtual auto OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY) -> bool { return false; }

		virtual auto OnWindowMoved(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InX, int32 InY) -> void {};
	};
} // namespace Durin
