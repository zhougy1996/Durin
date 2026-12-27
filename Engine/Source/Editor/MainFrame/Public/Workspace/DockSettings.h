#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MainFrameAPI.h"
#include "Misc/FilePath.h"

namespace Durin::MainFrame
{
	// Selects the profile for the two-window workspace. A profile and its file
	// must always describe the same set of available panels.
	class FHostDockPolicy
	{
	public:
		explicit FHostDockPolicy(const char* BrowserOverride = nullptr)
			: Retained(!BrowserOverride || std::string_view(BrowserOverride) == "1") {}

		auto UsesRetainedBrowser() const -> bool { return Retained; }
		auto FileName() const -> const char* { return Retained ? "HostBrowser.dock" : "Host.dock"; }
		MAINFRAME_API auto MakeProfile() const -> Dock::FProfile;

	private:
		bool Retained;
	};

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
