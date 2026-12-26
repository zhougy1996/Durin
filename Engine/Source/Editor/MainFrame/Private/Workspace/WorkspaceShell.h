#pragma once

#include "CoreMinimal.h"
#include "Framework/DockSpawners.h"
#include "Framework/RetainedWorkspace.h"
#include "Workspace/DockSettings.h"

namespace Durin
{
	class FAssetEditorToolkit;
	class FDockProjection;
	class MButton;
	class MSizeBox;
	class MWindow;
}

namespace Durin::MainFrame
{
	class FEditorHostWindows;

	// Bound to one Level session. Window callbacks never own the session or the shell.
	class FWorkspaceShell final : public std::enable_shared_from_this<FWorkspaceShell>
	{
	public:
		FWorkspaceShell(FEditorHostWindows& InWindows, FDockSettings& InLevel)
			: Windows(InWindows), Level(InLevel) {}
		~FWorkspaceShell();
		auto Mount(const FDockSettings& Host, const std::shared_ptr<FAssetEditorToolkit>& Owner, const Dock::FEnvironment& Env) -> bool;
		auto Owns(const std::shared_ptr<FAssetEditorToolkit>& Owner) const -> bool { return Toolkit.lock() == Owner; }
		auto Request(Dock::FEdit Edit) -> void;
		auto BeginFrame(const std::function<Dock::FEnvironment()>& Environment) -> void;
		auto Refresh() -> void;
		auto FocusViewport() -> void { Focus({"LevelEditor", "Viewport"}); }

	private:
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
		auto BuildShell(const Dock::FEnvironment& Env, FAreaHost& Area) -> std::shared_ptr<MWidget>;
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
		std::shared_ptr<FDockProjection> HostView;
		std::shared_ptr<MSizeBox> LevelSlot;
		std::shared_ptr<MWidget> PreviousContent;
		std::shared_ptr<MButton> Tools;
		std::optional<Dock::FEdit> Pending;
	};
}
