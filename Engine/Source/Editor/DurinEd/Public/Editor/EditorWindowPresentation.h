#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class FShaderMapBase;
	class FShaderType;

	// Fixed before the startup window is created, shared by Launch and MainFrame.
	DURINED_API auto UseRetainedEditorRoot() -> bool;
	DURINED_API auto PrepareEditorSurfaceShaders(FShaderMapBase& Map, std::span<const FShaderType* const> Types) -> bool;
}
