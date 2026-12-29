#pragma once

#include "Docking/DockLayout.h"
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
		auto GetProfile() const -> const FProfile& { return Profile; }
		MONA_API auto PersistLayout() const -> FLayout;
		MONA_API auto Mount(FMountArgs Args, const FKey& InitialTab = {}) -> bool;
		MONA_API auto Unmount() -> void;

		auto CanDragTabs() const -> bool { return Profile.bAllowTabDrag; }
		MONA_API auto FloatTabAt(const FKey& Key, FVector2d Point) -> bool;
		MONA_API auto RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool;
		MONA_API auto ResetLayout() -> bool;
		MONA_API auto ActivateTab(const FKey& Key) -> bool;
		MONA_API auto OpenTab(const FKey& Key, const FKey& Target = {}) -> bool;
		MONA_API auto CloseTab(FKey Key) -> bool;
		MONA_API auto MoveTab(const FKey& Key, const FKey& Target, bool Before = false) -> bool;
		MONA_API auto PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share = .5) -> bool;
		MONA_API auto FloatTab(const FKey& Key, std::string_view Display = {}) -> bool;
		MONA_API auto RedockArea(MDockingArea& Source) -> bool;
		auto GetPrimaryArea() const -> std::shared_ptr<MDockingArea> { return Areas.empty() ? nullptr : Areas.front(); }
		MONA_API auto FindArea(const FKey& Key) const -> MDockingArea*;
		MONA_API auto FindStackOutside(const FKey& Key) const -> FKey;
		MONA_API auto RequestSavePersistentLayout() -> void;

		auto SetOnPersistLayout(FOnPersistLayout Handler) -> void { Persist = std::move(Handler); }
		MONA_API auto SavePersistentLayout() -> bool;

	private:
		friend class Durin::MDockingArea;
		auto ScheduleLayoutSave(std::chrono::milliseconds Delay) -> void;
		auto ClearPendingLayoutSave() -> void;
		auto FindOpenablePanel(const FKey& Key, const MDockingArea* Source) const -> const FPanel*;
		auto CanDetach(const MDockingArea& Source) const -> bool;
		auto OnAreaChanged(MDockingArea* Source) -> void;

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
		FDelegateHandle PendingLayoutSave;
		bool bLayoutDirty = false;
		bool ResetPending = false;
	};
}
