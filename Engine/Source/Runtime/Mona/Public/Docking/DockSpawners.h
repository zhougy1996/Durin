#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MonaAPI.h"

namespace Durin
{
	class MWidget;

	// The provider holds the registration, the live projection owns the widgets.
	class FDockSpawners
	{
	public:
		using FFactory = std::function<std::shared_ptr<MWidget>(const Dock::FKey&)>;
		struct FRegistration;
		[[nodiscard]] MONA_API auto Register(std::string Scope, Dock::FPanel Panel, FFactory Factory)
			-> std::shared_ptr<FRegistration>;
		MONA_API auto GetOrSpawn(const Dock::FKey& Key) -> std::shared_ptr<MWidget>;

		MONA_API auto Find(const Dock::FKey& Key) const -> std::weak_ptr<FRegistration>;

	private:
		std::vector<std::weak_ptr<FRegistration>> Entries;
	};
}
