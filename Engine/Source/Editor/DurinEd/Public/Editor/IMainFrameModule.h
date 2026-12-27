#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class MWindow;
	class DEditorEngine;

	// Exposes the MainFrame module's lifecycle services without its concrete UI implementation.
	class IMainFrameModule : public IModuleInterface
	{
	public:
		virtual auto CreateDefaultMainFrame(
			DEditorEngine& Editor, std::shared_ptr<MWindow> StartupWindow) -> bool = 0;
		virtual auto DestroyMainFrame() -> void = 0;
		// Starts workspace providers, logging failures; the host then synchronizes services.
		virtual auto LoadWorkspaceModules() -> bool = 0;
		// Creates consumers after services are ready; clears OutError on success, fills it on failure.
		virtual auto InitializeWorkspaces(std::string& OutError) -> bool = 0;
		// After tool/script and world ticks, or only the project browser on failed startup.
		virtual auto TickMainFrame(float DeltaSeconds) -> void = 0;
	};
}
