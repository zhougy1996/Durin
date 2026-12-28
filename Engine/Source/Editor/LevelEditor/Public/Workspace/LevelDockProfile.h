#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "LevelEditorAPI.h"

namespace Durin::Dock { class FTabManager; }

namespace Durin::LevelEditor
{
	inline constexpr const char* LevelRootKey = "LevelEditor";
	inline constexpr const char* DiagnosticsPanel = "Rendering Diagnostics";
	inline constexpr double RightColumnShare = 0.24;
	inline constexpr double OutlinerShare = 0.35;
	// An empty key selects the primary stack. No target requests a floating window.
	LEVELEDITOR_API auto FindDockTarget(const Dock::FTabManager& Tabs, const Dock::FKey& Key) -> std::optional<Dock::FKey>;
	LEVELEDITOR_API auto MakeDockProfile() -> Dock::FProfile;
}
