#pragma once

#include "CoreMinimal.h"
#include "EditorToolbar.h"

namespace Durin { class DAssetEditorSubsystem; }

namespace Durin::MainFrame
{
	auto MakeWorkspaceMenu(std::vector<FEditorToolAction> Entries) -> std::shared_ptr<const FMonaMenu>;

	// Keep submenu identities and selection targets stable until the next menu opens.
	struct FWorkspaceAssetMenus
	{
		std::shared_ptr<const FMonaMenu> Recent, Editors, Reset;
		auto Capture(DAssetEditorSubsystem& Subsystem) -> void;
	};
}
