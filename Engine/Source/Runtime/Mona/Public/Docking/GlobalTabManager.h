#pragma once

#include "CoreMinimal.h"
#include "Docking/TabManager.h"

namespace Durin::Dock
{
	// One session owns the root layout and the local layouts of its Major tabs.
	// Managers refer back weakly. The window tree owns native windows.
	class FGlobalTabManager : public std::enable_shared_from_this<FGlobalTabManager>
	{
	public:
		MONA_API static auto Create(const std::shared_ptr<FTabManager>& Root, const std::shared_ptr<MWindow>& Window)
			-> std::shared_ptr<FGlobalTabManager>;
		MONA_API ~FGlobalTabManager();
		DURIN_NONCOPYABLE(FGlobalTabManager)

		auto GetRoot() const -> const std::shared_ptr<FTabManager>& { return Root; }
		MONA_API auto BindChild(const FKey& Major, const std::shared_ptr<FTabManager>& Child) -> bool;
		MONA_API auto FindChild(const FKey& Major) const -> std::shared_ptr<FTabManager>;
		struct FSnapshot
		{
			const FProfile& Profile;
			const FLayout& Layout;
			bool bReset;
		};
		using FSaveWorkspace = std::function<bool(FSnapshot Root, FSnapshot Main)>;
		// Only the root and its pinned workspace share a durable generation.
		MONA_API auto RestoreWorkspace(const FEnvironment& Env, FLayout Host, FLayout Main) -> bool;
		MONA_API auto SetOnPersistWorkspace(FSaveWorkspace Save) -> bool;
		// Search open rows, including background tabs, without activating them.
		MONA_API auto FindLiveTool(const FKey& Key) const -> std::shared_ptr<FTabManager>;
		MONA_API auto GetActiveChild() const -> std::shared_ptr<FTabManager>;

	private:
		friend class FTabManager;
		FGlobalTabManager() = default;
		struct FChild
		{
			FKey Major;
			std::shared_ptr<FTabManager> Manager;
		};
		std::shared_ptr<FTabManager> Root;
		std::weak_ptr<MWindow> RootWindow;
		std::vector<FChild> Children;
		std::weak_ptr<FTabManager> Active;

		auto OwnerOf(const FTabManager& Manager) const -> const FKey*;
		auto ParentFor(const FTabManager& Manager) const -> std::shared_ptr<MWindow>;
		auto SyncChildren() -> void;
		auto ShutdownChildren() -> void;
	};
}
