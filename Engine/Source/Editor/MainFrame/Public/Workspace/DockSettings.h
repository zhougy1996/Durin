#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MainFrameAPI.h"
#include "Misc/FilePath.h"

namespace Durin::Dock { class FTabManager; }

namespace Durin::MainFrame
{
	MAINFRAME_API auto MakeHostDockProfile() -> Dock::FProfile;

	// Restore one project profile and bind its persistence destination.
	MAINFRAME_API auto LoadDockLayout(FFilePath File, Dock::FProfile Profile, const Dock::FEnvironment& Env)
		-> std::shared_ptr<Dock::FTabManager>;
}
