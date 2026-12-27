#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "LevelEditorAPI.h"

namespace Durin::LevelEditor
{
	inline constexpr const char* LevelRootKey = "LevelEditor";
	inline constexpr const char* DiagnosticsPanel = "Rendering Diagnostics";
	inline constexpr double RightColumnShare = 0.24;
	inline constexpr double OutlinerShare = 0.35;
	LEVELEDITOR_API auto OpenDockPanel(const Dock::FLayout& Layout, FVector2f Extent, std::string_view Panel) -> Dock::FEdit;
	LEVELEDITOR_API auto MakeDockProfile() -> Dock::FProfile;
	LEVELEDITOR_API auto ArrangeDockRoot(const Dock::FNode& Root, FVector2f Extent, const Dock::FKey& Preferred) -> Dock::FNode;
}
