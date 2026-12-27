#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MainFrameAPI.h"
#include "Misc/FilePath.h"

namespace Durin::MainFrame
{
	MAINFRAME_API auto MakeHostDockProfile() -> Dock::FProfile;

	// One independent file per profile. Failed reads block automatic replacement.
	class FDockSettings
	{
	public:
		MAINFRAME_API FDockSettings(FFilePath File, Dock::FProfile Profile, const Dock::FEnvironment& Env);
		auto GetLayout() const -> const Dock::FLayout& { return Layout; }
		auto GetProfile() const -> const Dock::FProfile& { return Profile; }
		auto GetScope() const -> const std::string& { return Profile.Scope; }
		auto IsProtected() const -> bool { return bProtected; }
		// Startup admission may need a foreground tab before the first scene receipt.
		MAINFRAME_API auto SelectForStartup(const Dock::FEnvironment& Env, const Dock::FKey& Key) -> bool;
		// Preview and publish a split or floating area without persisting an intermediate tab.
		MAINFRAME_API auto Preview(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) const -> std::optional<Dock::FLayout>;
		MAINFRAME_API auto Commit(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) -> bool;

	private:
		FFilePath File;
		Dock::FProfile Profile;
		Dock::FLayout Layout;
		bool bProtected = false;
	};
}
