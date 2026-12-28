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
	class FGenericWindow;
	class MStatusBar;
	class MWidgetDrawer;
	class FAssetEditorToolkit;
	class MDockingArea;
	class MButton;
	class MModalLayer;
	class MSizeBox;
	class MWindow;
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
		FWorkspaceShell(FEditorHostWindows& InWindows, Dock::FTabManager& InLevel)
			: Windows(InWindows), Level(InLevel) {}
		~FWorkspaceShell();
		enum class EDrawerRequest { None, ToggleConsole, ConsoleWindow, ToggleBrowser, ToggleDock, Reveal, Dismiss, SwitchTool };
		auto InitializeTools(const std::shared_ptr<FConsoleSession>& Session, DEditorEngine& Editor) -> void;
		auto ShowsConsoleDrawer() const -> bool;
		auto ShowsConsoleWindow() const -> bool { return ConsoleWindow.IsOpen(); }
		auto UpdateTools(EDrawerRequest Request, DEditorEngine& Editor, const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto ResetHost() -> void { HostEdit = Dock::FEdit{Dock::EAction::Reset}; }
		auto ShowsBrowserDrawer() const -> bool { return DrawerArea != nullptr; }
		auto IsBrowserDocked() const -> bool;
		auto IsBrowsing() const -> bool { return ShowsBrowserDrawer() || IsBrowserDocked(); }
		auto Mount(Dock::FTabManager& Host, std::shared_ptr<ContentBrowser::IRetainedBrowser> InBrowser, const std::shared_ptr<FAssetEditorToolkit>& Owner, const Dock::FEnvironment& Env) -> bool;
		auto Request(Dock::FEdit Edit) -> void;
		auto BeginFrame(const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Tick(float DeltaSeconds) -> void;
		auto HasDialog() const -> bool { return Dialog != nullptr; }

	private:
		auto UpdateDrawers(EDrawerRequest Request, const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Activate() const -> bool;
		auto CreateLevelArea() -> std::shared_ptr<MDockingArea>;
		auto PresentAreas(const Dock::FLayout& Layout, const Dock::FEnvironment& Env, FVector2f Extent,
			const Dock::FKey& Selection, const std::function<bool()>& CanCommit) -> bool;
		auto ApplyEdit(const Dock::FEdit& Edit, const Dock::FEnvironment& Env, FVector2f Extent) -> bool;
		struct FAreaHost
		{
			std::shared_ptr<MWindow> Window;
			std::shared_ptr<MDockingArea> DockArea;
			uint64 Id = 0;
			FVector2d Origin{};
			FVector2f Size{};
			float Scale = 0;
		};
		struct FAreaContent
		{
			std::shared_ptr<MWidget> MenuBar;
			std::shared_ptr<MWidget> Level;
		};
		auto BuildAreaContent(const Dock::FEnvironment& Env, FAreaHost& Area) -> FAreaContent;
		std::vector<FAreaHost> Areas;
		auto Reserve(const Dock::FBounds& Bounds, const Dock::FEnvironment& Env, const std::shared_ptr<MDockingArea>& Area) -> std::shared_ptr<MWindow>;
		auto Retire(const std::shared_ptr<MWindow>& Window) -> void;
		auto Drop(Dock::FEdit Edit, FVector2d Point) -> void;
		auto TrackPlacement(const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Focus(const Dock::FKey& Key) -> void;
		std::function<bool()> ValidateDrop;
		std::optional<FVector2d> DropPoint;
		std::chrono::steady_clock::time_point LastPlacementCheck{};
		bool bFocusAfterRefresh = false;
		Dock::FKey Preferred{"LevelEditor", "Viewport"};
		FVector2f LastExtent{};
		auto Open(std::string_view Panel) -> void;

		FEditorHostWindows& Windows;
		Dock::FTabManager& Level;
		std::weak_ptr<FAssetEditorToolkit> Toolkit;
		std::weak_ptr<IRetainedWorkspace> Workspace;
		FDockSpawners Spawners;
		std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Providers;
		auto CreateHostArea(bool Drawer = false) -> std::shared_ptr<MDockingArea>;
		auto EditHost(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) -> bool;
		Dock::FTabManager* HostTabs = nullptr;
		std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser;
		std::weak_ptr<FGenericWindow> PreviousWindow;
		std::shared_ptr<MStatusBar> StatusBar;
		std::shared_ptr<MWidget> LevelBody;
		std::shared_ptr<MWidget> Frame;
		std::shared_ptr<MModalLayer> Modal;
		std::shared_ptr<FWorkspaceDialog> Dialog;
		std::shared_ptr<MConsole> Console;
		std::shared_ptr<MActivityToasts> Toasts;
		std::shared_ptr<MWidgetDrawer> ConsoleBody, BrowserBody;
		FEditorToolWindow ConsoleWindow;
		std::shared_ptr<MButton> DockButton;
		std::shared_ptr<MSizeBox> DrawerSlot;
		std::shared_ptr<MDockingArea> HostDock;
		std::shared_ptr<MDockingArea> DrawerArea;
		std::optional<Dock::FEdit> HostEdit;
		EDrawerRequest PendingDrawer = EDrawerRequest::None;
		std::shared_ptr<MWidget> FileMenu;
		std::optional<Dock::FEdit> Pending;
	};
}
