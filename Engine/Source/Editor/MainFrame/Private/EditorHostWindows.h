#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FGenericWindow;
	class MWindow;
	class MWidget;
}

namespace Durin::MainFrame
{
	// The native callback requests closure. Detach content at the next frame boundary.
	class FEditorToolWindow final
	{
	public:
		FEditorToolWindow() = default;
		FEditorToolWindow(const FEditorToolWindow&) = delete;
		auto operator=(const FEditorToolWindow&) -> FEditorToolWindow& = delete;
		~FEditorToolWindow();
		auto Open(const char* Title, const std::shared_ptr<MWidget>& Body) -> bool;
		auto IsOpen() const -> bool { return Window != nullptr; }
		auto RequestClose() -> void { bClosing = true; }
		auto SettleClose() -> void;
		auto Close() -> void;

	private:
		std::shared_ptr<MWindow> Window;
		std::weak_ptr<FGenericWindow> Previous;
		bool bClosing = false;
	};

	// The primary owns application close. Only Tools receives immediate UI callbacks.
	class FEditorHostWindows
	{
	public:
		auto Initialize(std::shared_ptr<MWindow> Startup, std::string Title, FIntPoint Size, bool bMaximize) -> bool;
		auto Show() const -> void;
		auto SetToolsDrawCallback(std::function<void()> Draw) -> bool;
		auto HideTools() const -> void;
		auto RevealTools() const -> void;
		auto ResetHandlers() const -> void;

		std::shared_ptr<MWidget> StartupContent;
		std::shared_ptr<MWindow> Primary;
		std::shared_ptr<MWindow> Tools;

	private:
		std::function<void()> DrawTools;
	};
}
