#pragma once

#include "CoreMinimal.h"
#include "Docking/DockSpawners.h"
#include "Delegates/Delegate.h"
#include "MonaAPI.h"

namespace Durin { class MDockingArea; class MWidget; class MWindow; }

namespace Durin::Dock
{
	MONA_API auto GetEnvironment(const MWindow& Primary) -> FEnvironment;

	enum class EDockDirection { Left, Right, Above, Below };

	// Mounted areas own their trees. Keep a snapshot only while no host is attached.
	class FTabManager : public std::enable_shared_from_this<FTabManager>
	{
	public:
		using FGuard = std::function<bool()>;
		using FResolve = std::function<std::shared_ptr<MWidget>(const FKey&)>;
		struct FMountArgs
		{
			FResolve Resolve;
			FResolve MakeTabContent;
			bool bDocumentTabs = false;
			std::weak_ptr<MWindow> ParentWindow;
			std::function<std::shared_ptr<MWidget>(const std::shared_ptr<MDockingArea>&)> DecorateWindow;
			// A rejected edit returns an empty guard. Recheck the target before publishing a transfer.
			std::function<FGuard(bool bDetaching)> BeginEdit;
			std::function<void(const FKey&)> OnTabForegrounded;
			std::function<void(const FKey&)> OnTabClosed;
		};
		using FOnPersistLayout = std::function<bool(const FProfile&, const FLayout&, bool Reset)>;

		MONA_API FTabManager(FProfile Profile, const FEnvironment& Env);
		MONA_API ~FTabManager();
		FTabManager(const FTabManager&) = delete;
		auto operator=(const FTabManager&) -> FTabManager& = delete;
		[[nodiscard]] MONA_API auto RegisterSpawner(const FPanel& Panel, FResolve Factory) -> std::shared_ptr<FDockSpawners::FRegistration>;
		// Reject deferred work after withdrawal, even if the same key is registered again.
		MONA_API auto CaptureProvider(const FKey& Key) -> FGuard;
		// Reveal the owning Major and window before creating another instance.
		MONA_API auto InvokeTab(const FKey& Key) -> bool;
		MONA_API auto WindowFor(const FKey& Key) const -> std::shared_ptr<MWindow>;
		auto GetProfile() const -> const FProfile& { return Profile; }
		MONA_API auto PersistLayout() const -> FLayout;
		MONA_API auto Mount(FMountArgs Args, const FKey& InitialTab = {}) -> bool;
		MONA_API auto Unmount() -> void;

		auto CanDragTab(const FKey& Key) const -> bool { return Profile.bAllowTabDrag && Profile.Admit(Key, {EPlacement::TabWell}); }
		MONA_API auto CanDock(const FKey& Key, const FKey& Target, EPlacement Kind,
			const FTabManager* DragSource = nullptr) const -> bool;
		// A floating tree moves as a unit only within its owning manager.
		MONA_API auto CanDockArea(const FKey& Selected, const FKey& Target, EPlacement Kind) const -> bool;
		MONA_API auto DockArea(FKey Selected, const FKey& Target, EPlacement Kind, bool Before, EDockDirection Side) -> bool;
		MONA_API auto FloatTabAt(const FKey& Key, FVector2d Point) -> bool;
		MONA_API auto RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool;
		MONA_API auto ResetLayout() -> bool;
		MONA_API auto ActivateTab(const FKey& Key) -> bool;
		MONA_API auto OpenTab(const FKey& Key, const FKey& Target = {}) -> bool;
		// Reopen in the last surviving local slot or split the primary tree.
		MONA_API auto DockTool(const FKey& Key, EDockDirection Side, double Share) -> bool;
		MONA_API auto CloseTab(FKey Key) -> bool;
		MONA_API auto MoveTab(const FKey& Key, const FKey& Target, bool Before = false) -> bool;
		MONA_API auto PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share = .5) -> bool;
		MONA_API auto FloatTab(const FKey& Key, std::string_view Display = {}) -> bool;
		auto GetPrimaryArea() const -> std::shared_ptr<MDockingArea> { return Areas.empty() ? nullptr : Areas.front(); }
		MONA_API auto FindArea(const FKey& Key) const -> MDockingArea*;
		MONA_API auto RequestSavePersistentLayout() -> void;

		auto SetOnPersistLayout(FOnPersistLayout Handler) -> void { Persist = std::move(Handler); }
		MONA_API auto SavePersistentLayout() -> bool;

	private:
		friend class Durin::MDockingArea;
		friend class FGlobalTabManager;
		std::weak_ptr<class FGlobalTabManager> Global;
		FDockSpawners Spawners;
		auto CaptureRow(const FKey& Key) -> FGuard;
		auto AdoptLayout(FLayout Layout) -> void;
		auto Registry(const FKey& Key) -> FDockSpawners*;
		auto Foreground(const FKey& Key) -> void;
		auto CloseArea(MDockingArea& Source) -> bool;
		auto ScheduleLayoutSave(std::chrono::milliseconds Delay) -> void;
		auto ClearPendingLayoutSave() -> void;
		auto Admit(const FKey& Key, EPlacement Kind, const MDockingArea* Source,
			const MDockingArea* Destination, const FKey& Target = {}) const -> const FPanel*;
		auto SourceFor(const FKey& Key) const -> MDockingArea*;
		struct FIncoming
		{
			FKey Key;
			FGuard Current;
		};
		const FIncoming* Incoming = nullptr;
		auto Receive(const FKey& Key, MDockingArea* Source, MDockingArea& Destination, const FKey& Target,
			const std::function<bool()>& Publish) -> bool;
		auto OnAreaChanged(MDockingArea* Source) -> void;
		auto ConsumeHidden(const FKey& Key) -> void;

		auto CreateArea(const FMountArgs& Args, FBounds Bounds, const FEnvironment& Env,
			const FPanel* NewPanel = nullptr) -> std::shared_ptr<MDockingArea>;
		auto OpenFloatingTab(const FKey& Key, FBounds Bounds, const FEnvironment& Env) -> bool;

		std::vector<std::shared_ptr<MDockingArea>> Areas;
		FMountArgs Host;
		bool bApplyingTransfer = false;

		FProfile Profile;
		std::vector<FArea> RestoredAreas;
		std::vector<FKey> Hidden;
		FOnPersistLayout Persist;
		std::weak_ptr<FTabManager> SaveOwner;
		FDelegateHandle PendingLayoutSave;
		bool bLayoutDirty = false;
		bool ResetPending = false;
	};
}
