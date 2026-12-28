#pragma once

#include "Docking/DockLayout.h"

namespace Durin::Dock
{
	// Owns the logical tree, including splits temporarily folded by a small host.
	// Presentation can reject an edit. Persistence only observes accepted layouts.
	class FTabManager
	{
	public:
		using FPresent = std::function<bool(const FLayout&)>;
		using FOnPersistLayout = std::function<bool(const FProfile&, const FLayout&, bool Reset)>;

		MONACORE_API FTabManager(FProfile Profile, const FEnvironment& Env);
		FTabManager(const FTabManager&) = delete;
		auto operator=(const FTabManager&) -> FTabManager& = delete;
		FTabManager(FTabManager&&) = default;
		auto GetProfile() const -> const FProfile& { return Profile; }
		auto GetLayout() const -> const FLayout& { return Layout; }
		MONACORE_API auto RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool;
		MONACORE_API auto SelectForStartup(const FKey& Key) -> bool;
		MONACORE_API auto UpdateAreaPlacement(const FEnvironment& Env, uint64 AreaId, FBounds Bounds) -> bool;
		MONACORE_API auto Apply(const FEnvironment& Env, const FEdit& Edit, const FPresent& Present = {}) -> bool;

		auto SetOnPersistLayout(FOnPersistLayout Handler) -> void { Persist = std::move(Handler); }
		MONACORE_API auto SavePersistentLayout() -> bool;
		auto IsSaveDue() const -> bool { return SaveAfter && std::chrono::steady_clock::now() >= *SaveAfter; }

	private:
		auto RequestSavePersistentLayout(bool Reset = false) -> void;
		auto EditLayout(FLayout& Next, const FEdit& Edit) const -> bool;

		FProfile Profile;
		FLayout Layout;
		FOnPersistLayout Persist;
		std::optional<std::chrono::steady_clock::time_point> SaveAfter;
		bool ResetPending = false;
	};
}
