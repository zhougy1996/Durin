#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "Settings/MainFrameSettings.h"

namespace Durin
{
	class FGenericWindow;
	class MWindow;
	class MWidget;
}

namespace Durin::MainFrame
{
	// Detach content outside the input path that requested closure.
	class FEditorToolWindow final
	{
	public:
		FEditorToolWindow() = default;
		FEditorToolWindow(const FEditorToolWindow&) = delete;
		auto operator=(const FEditorToolWindow&) -> FEditorToolWindow& = delete;
		~FEditorToolWindow();
		auto Open(const char* Title, const std::shared_ptr<MWidget>& Body,
			FVector2f Desired = {840, 460}, FVector2f Minimum = {620, 240}) -> bool;
		auto IsOpen() const -> bool { return Window != nullptr; }
		auto RequestClose() -> void;
		std::function<bool()> CanClose;
		std::function<void()> OnClosed;
		auto Close() -> void;

	private:
		std::shared_ptr<MWindow> Window;
		std::weak_ptr<FGenericWindow> Previous;
		std::shared_ptr<void> PendingClose;
	};

	class FEditorHostWindows
	{
	public:
		auto Initialize(std::shared_ptr<MWindow> Startup, std::string Title, DEngine& Engine) -> bool;
		auto Shutdown() -> void;

		FMainFrameSettings Settings;
		std::shared_ptr<MWindow> Primary;

	private:
		auto RequestPlacementSave() -> void;
		FDelegateHandle PendingPlacementSave;
	};
}
