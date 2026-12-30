#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MainFrameAPI.h"
#include "Misc/FilePath.h"

namespace Durin::Dock { class FGlobalTabManager; }

namespace Durin::MainFrame
{
	extern MAINFRAME_API const Dock::FKey LevelKey;
	extern MAINFRAME_API const Dock::FKey BrowserKey;
	MAINFRAME_API auto MakeLevelDockProfile() -> Dock::FProfile;
	MAINFRAME_API auto MakeHostDockProfile() -> Dock::FProfile;

	// Restore the registered Host and Level profiles as a single workspace.
	MAINFRAME_API auto LoadDockWorkspace(const FFilePath& Directory, Dock::FGlobalTabManager& Session,
		const Dock::FEnvironment& Env) -> bool;
}
