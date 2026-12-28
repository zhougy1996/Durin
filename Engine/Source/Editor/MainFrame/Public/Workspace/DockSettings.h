#pragma once

#include "CoreMinimal.h"
#include "Docking/TabManager.h"
#include "MainFrameAPI.h"
#include "Misc/FilePath.h"

namespace Durin::MainFrame
{
	MAINFRAME_API auto MakeHostDockProfile() -> Dock::FProfile;

	// Restore one project profile and bind its persistence destination.
	MAINFRAME_API auto LoadDockLayout(FFilePath File, Dock::FProfile Profile, const Dock::FEnvironment& Env)
		-> Dock::FTabManager;
}
