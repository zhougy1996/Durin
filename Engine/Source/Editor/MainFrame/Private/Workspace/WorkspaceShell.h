#pragma once

#include "CoreMinimal.h"
#include "EditorHostWindows.h"
#include "Framework/DockSpawners.h"
#include "Framework/RetainedWorkspace.h"
#include "Workspace/DockSettings.h"

namespace Durin
{
	namespace ContentBrowser { class IRetainedBrowser; }
	class DEditorEngine;
	class FGenericWindow;
	class FStatusBar;
	class MWidgetDrawer;
	class FAssetEditorToolkit;
	class FDockProjection;
	class MButton;
	class MLabel;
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
		FWorkspaceShell(FEditorHostWindows& InWindows, FDockSettings& InLevel)
			: Windows(InWindows), Level(InLevel) {}
		~FWorkspaceShell();
		enum class EDrawerRequest { None, ToggleConsole, ConsoleWindow, ToggleBrowser, ToggleDock, Reveal, Dismiss, SwitchTool };
		auto InitializeTools(const std::shared_ptr<FConsoleSession>& Session, DEditorEngine& Editor) -> void;
		auto ShowsConsoleDrawer() const -> bool;
		auto ShowsConsoleWindow() const -> bool { return ConsoleWindow.IsOpen(); }
		auto UpdateTools(EDrawerRequest Request, DEditorEngine& Editor, const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto ResetHost() -> void { HostEdit = Dock::FEdit{Dock::EAction::Reset}; }
		auto ShowsBrowserDrawer() const -> bool { return DrawerView != nullptr; }
		auto IsBrowserDocked() const -> bool;
		auto IsBrowsing() const -> bool { return ShowsBrowserDrawer() || IsBrowserDocked(); }
		auto Mount(FDockSettings& Host, std::shared_ptr<ContentBrowser::IRetainedBrowser> InBrowser, const std::shared_ptr<FAssetEditorToolkit>& Owner, const Dock::FEnvironment& Env) -> bool;
		auto GetWorkspace() const -> std::shared_ptr<IRetainedWorkspace> { return Workspace.lock(); }
		auto Request(Dock::FEdit Edit) -> void;
		auto BeginFrame(const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto PollDialog() -> void;
		auto Refresh(std::shared_ptr<FWorkspaceDialog> Next) -> void;
		auto HasDialog() const -> bool { return Dialog != nullptr; }

	private:
		auto UpdateDrawers(EDrawerRequest Request, const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Activate() const -> bool;
		auto Project(const Dock::FNode& Root) -> std::shared_ptr<FDockProjection>;
		auto Reconcile(FVector2f Extent, const Dock::FEdit* Edit, const Dock::FEnvironment& Env) -> bool;
		struct FAreaHost
		{
			std::shared_ptr<MWindow> Window;
			std::shared_ptr<MSizeBox> Slot;
			std::shared_ptr<FDockProjection> View;
			Dock::FNode Presented;
			std::function<void()> RefreshBars;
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
		auto Reserve(const Dock::FBounds& Bounds, const Dock::FEnvironment& Env) -> std::shared_ptr<MWindow>;
		auto Retire(const std::shared_ptr<MWindow>& Window) -> void;
		auto Drop(Dock::FEdit Edit, FVector2d Point) -> void;
		auto TrackPlacement(const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Focus(const Dock::FKey& Key) -> void;
		std::function<bool()> ValidateDrop;
		std::optional<FVector2d> DropPoint;
		std::chrono::steady_clock::time_point LastPlacementCheck{};
		bool bRepairPreview = false;
		bool bFocusAfterRefresh = false;
		Dock::FKey Preferred{"LevelEditor", "Viewport"};
		FVector2f LastExtent{};
		auto Open(std::string_view Panel) -> void;

		FEditorHostWindows& Windows;
		FDockSettings& Level;
		std::weak_ptr<FAssetEditorToolkit> Toolkit;
		std::weak_ptr<IRetainedWorkspace> Workspace;
		FDockSpawners Spawners;
		std::vector<std::shared_ptr<FDockSpawners::FRegistration>> Providers;
		struct FHostProjection
		{
			std::shared_ptr<FDockProjection> View;
			std::shared_ptr<MLabel> LevelTitle;
		};
		auto ProjectHost(const Dock::FNode& Root, bool Drawer = false) -> FHostProjection;
		auto EditHost(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) -> bool;
		FDockSettings* HostSettings = nullptr;
		std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser;
		std::weak_ptr<FGenericWindow> PreviousWindow;
		std::shared_ptr<FStatusBar> StatusBar;
		std::shared_ptr<MWidget> LevelBody;
		std::shared_ptr<MWidget> Frame;
		std::shared_ptr<MModalLayer> Modal;
		std::shared_ptr<FWorkspaceDialog> Dialog;
		std::shared_ptr<MConsole> Console;
		std::shared_ptr<MActivityToasts> Toasts;
		std::shared_ptr<MWidgetDrawer> ConsoleBody, BrowserBody;
		FEditorToolWindow ConsoleWindow;
		std::shared_ptr<MButton> DockButton;
		std::shared_ptr<MSizeBox> HostSlot, DrawerSlot;
		FHostProjection HostDock;
		std::shared_ptr<FDockProjection> DrawerView;
		std::optional<Dock::FEdit> HostEdit;
		EDrawerRequest PendingDrawer = EDrawerRequest::None;
		std::shared_ptr<MSizeBox> LevelSlot;
		std::shared_ptr<MWidget> FileMenu;
		std::optional<Dock::FEdit> Pending;
	};
}
