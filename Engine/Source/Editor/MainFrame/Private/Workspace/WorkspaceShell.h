#pragma once

#include "CoreMinimal.h"
#include "EditorHostWindows.h"
#include "Framework/DockSpawners.h"
#include "Framework/RetainedWorkspace.h"
#include "Docking/TabManager.h"

namespace Durin
{
	namespace ContentBrowser { class IRetainedBrowser; }
	class DEditorEngine;
	class MDrawerArea;
	class MWidgetDrawer;
	class FAssetEditorToolkit;
	class MDockingArea;
	class MModalLayer;
}

namespace Durin::MainFrame
{
	class FConsoleSession;
	class MConsole;
	class MActivityToasts;

	// Bound to one Level session. Window callbacks never own the session or the shell.
	class FWorkspaceShell final : public std::enable_shared_from_this<FWorkspaceShell>
	{
	public:
		explicit FWorkspaceShell(FEditorHostWindows& InWindows) : Windows(InWindows) {}
		~FWorkspaceShell();
		auto ToggleBrowserDrawer() -> void;
		auto ToggleBrowserDock() -> void;
		auto RevealBrowser() -> void;
		auto ToggleConsoleDrawer() -> void;
		auto OpenConsoleWindow() -> void;
		auto InitializeTools(const std::shared_ptr<FConsoleSession>& Session, DEditorEngine& Editor) -> void;
		auto ShowsConsoleDrawer() const -> bool;
		auto ShowsConsoleWindow() const -> bool { return ConsoleWindow.IsOpen(); }
		auto ShowsBrowserDrawer() const -> bool;
		auto IsBrowserDocked() const -> bool;
		auto ResetHostLayout() -> void;
		auto Mount(std::shared_ptr<ContentBrowser::IRetainedBrowser> InBrowser, const std::shared_ptr<FAssetEditorToolkit>& Owner) -> bool;
		auto Tick(float DeltaSeconds) -> void;
		auto HasDialog() const -> bool { return Dialog != nullptr; }

	private:
		auto Activate() const -> bool;
		auto DecorateLevelWindow(const std::shared_ptr<MDockingArea>& Area) -> std::shared_ptr<MWidget>;
		auto ResetLevel() -> void;
		struct FAreaContent
		{
			std::shared_ptr<MWidget> MenuBar;
			std::shared_ptr<MWidget> Level;
		};
		auto BuildAreaContent(const std::shared_ptr<MDockingArea>& DockArea) -> FAreaContent;
		auto Focus(const Dock::FKey& Key) -> void;
		Dock::FKey Preferred{"LevelEditor", "Viewport"};
		auto Open(std::string_view Panel) -> void;

		FEditorHostWindows& Windows;
		std::shared_ptr<Dock::FTabManager> HostTabs, LevelTabs;
		std::weak_ptr<FAssetEditorToolkit> Toolkit;
		std::weak_ptr<IRetainedWorkspace> Workspace;
		FDockSpawners Spawners;
		std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Providers;
		auto MakeHostTabContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget>;
		std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser;
		std::shared_ptr<MDrawerArea> Drawers;
		std::shared_ptr<MWidget> LevelBody;
		std::shared_ptr<MWidget> Frame;
		std::shared_ptr<MModalLayer> Modal;
		std::shared_ptr<FWorkspaceDialog> Dialog;
		std::shared_ptr<MConsole> Console;
		std::shared_ptr<MActivityToasts> Toasts;
		std::shared_ptr<MWidgetDrawer> ConsoleBody, BrowserBody;
		FEditorToolWindow ConsoleWindow;
		std::shared_ptr<MWidget> FileMenu;
	};
}
