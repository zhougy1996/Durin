#pragma once

#include "CoreMinimal.h"
#include "MainFrameAPI.h"

namespace Durin
{
	class MDrawerArea;
	class MWidget;
	class MWidgetDrawer;
	namespace ContentBrowser { class IRetainedBrowser; }
	namespace Dock { class FGlobalTabManager; }
}

namespace Durin::MainFrame
{
	// The editor owns drawer presentation. Mona owns every live tab location.
	class FBrowserDock final : public std::enable_shared_from_this<FBrowserDock>
	{
	public:
		MAINFRAME_API static auto Create(const std::shared_ptr<Dock::FGlobalTabManager>& Session,
			std::shared_ptr<MDrawerArea> Drawers, std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser)
			-> std::shared_ptr<FBrowserDock>;
		MAINFRAME_API auto Content() const -> std::shared_ptr<MWidget>;
		MAINFRAME_API auto IsDocked() const -> bool;
		MAINFRAME_API auto IsOpen() const -> bool;
		MAINFRAME_API auto CanYield() const -> bool;
		MAINFRAME_API auto Focus() -> void;
		MAINFRAME_API auto Reveal() -> void;
		MAINFRAME_API auto ToggleDock() -> void;

	private:
		auto Initialize() -> bool;
		auto OpenDrawer() -> void;
		std::weak_ptr<Dock::FGlobalTabManager> Global;
		std::shared_ptr<MDrawerArea> Drawers;
		std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser;
		std::shared_ptr<MWidgetDrawer> Body;
	};
}
