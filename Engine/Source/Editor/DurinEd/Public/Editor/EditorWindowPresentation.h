#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class MWindow;
	class MWidget;
	class FShaderMapBase;

	DURINED_API auto MountEditorWindow(const std::shared_ptr<MWindow>& Panel,
		const std::shared_ptr<MWidget>& Content) -> bool;
	class FShaderType;

	// Fixed before the startup window is created, shared by Launch and MainFrame.
	DURINED_API auto UseRetainedEditorRoot() -> bool;
	DURINED_API auto PrepareEditorSurfaceShaders(FShaderMapBase& Map, std::span<const FShaderType* const> Types) -> bool;
}
