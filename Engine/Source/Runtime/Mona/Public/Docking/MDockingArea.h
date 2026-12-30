#pragma once

#include "CoreMinimal.h"
#include "Docking/TabManager.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MWindow;

	// Each area owns its live splitter tree. Only foreground bodies are mounted.
	class MDockingArea final : public MSizeBox
	{
		using MSizeBox::SetContent;
		struct FMountKey { explicit FMountKey() = default; };

	public:
		explicit MDockingArea(FMountKey);
		MONA_API ~MDockingArea() override;
		DURIN_NONCOPYABLE(MDockingArea)

		auto GetTabManager() const -> std::shared_ptr<Dock::FTabManager> { return Manager.lock(); }
		// Embedded areas leave their host window under application control.
		auto GetManagedWindow() const -> std::shared_ptr<MWindow> { return ManagedWindow.lock(); }
		MONA_API auto GatherPersistentLayout() const -> Dock::FNode;
		MONA_API auto Focus(const Dock::FKey& Key) const -> bool;
		MONA_API auto ContainsTab(const Dock::FKey& Key) const -> bool;
		MONA_API auto GetFirstForegroundTab() const -> const Dock::FKey*;
		MONA_API auto HasSingleStack() const -> bool;
		MONA_API auto IsVisible(const Dock::FKey& Key) const -> bool;

	private:
		friend class Dock::FTabManager;
		std::weak_ptr<Dock::FTabManager> Manager;
		std::weak_ptr<MWindow> ManagedWindow;
		Dock::FBounds Placement;
		auto ShowWindow() -> void;
		auto Unbind() -> void;
		auto RequestClose() -> void;
		auto GatherPlacement(const Dock::FEnvironment* Env) const -> Dock::FBounds;
		struct FArguments
		{
			std::weak_ptr<Dock::FTabManager> Manager;
			const Dock::FTabManager::FMountArgs& Mount;
			std::shared_ptr<MWindow> Window;
			Dock::FBounds Placement;
		};
		auto Construct(FArguments Args) -> void;
		auto Restore(const Dock::FNode& Node) -> bool;
		auto TabCount() const -> size_t;
		auto CanSplitAt(const Dock::FKey& Target) -> bool;
		auto Reset(const Dock::FNode& Node, std::span<const std::shared_ptr<MDockingArea>> Retiring) -> bool;
		auto HasCurrentProvider(const Dock::FKey& Key) const -> bool;
		auto BringTabToFront(const Dock::FKey& Key) -> bool;
		auto CloseTab(const Dock::FKey& Key, bool Remember) -> bool;
		auto InsertTab(const Dock::FKey& Key, const Dock::FKey& Target, bool Before, MDockingArea* Source) -> bool;
		auto PlaceNode(const Dock::FKey& Key, const Dock::FKey& Target, Dock::EDockDirection Direction, double Share,
			MDockingArea* Source) -> bool;
		auto OpenFloatingTab(const Dock::FKey& Key, MDockingArea* Source) -> bool;
		auto AcceptArea(MDockingArea& Source, const Dock::FKey& Selected, const Dock::FKey& Target = {},
			bool Before = false, std::optional<Dock::EDockDirection> Side = {}) -> bool;
		auto CanAcceptArea(const MDockingArea& Source, const Dock::FKey& Target, Dock::EPlacement Kind) -> bool;
		struct FState;
		std::unique_ptr<FState> State;
	};
}
