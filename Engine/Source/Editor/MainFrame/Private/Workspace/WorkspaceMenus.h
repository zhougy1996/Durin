#pragma once

#include "CoreMinimal.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin { class DAssetEditorSubsystem; }

namespace Durin::MainFrame
{
	// Keep submenu identities and selection targets stable until the next menu opens.
	struct FWorkspaceAssetMenus
	{
		std::shared_ptr<const FMenuEntries> Recent, Editors, Reset;
		auto Capture(DAssetEditorSubsystem& Subsystem) -> void;
	};
}
