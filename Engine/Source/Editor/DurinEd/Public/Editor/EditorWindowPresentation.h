#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class MWindow;
	class MWidget;
	class FShaderMapBase;

	struct FEditorWindowPlacement
	{
		FVector2f Origin, Size, Minimum;
	};
	// Work bounds and returned origin are desktop coordinates. Client sizes are logical.
	DURINED_API auto FitEditorWindow(FVector2f Origin, FVector2f WorkSize, float Scale,
		FVector2f Desired, FVector2f Minimum) -> FEditorWindowPlacement;
	DURINED_API auto MountEditorWindow(const std::shared_ptr<MWindow>& Panel,
		const std::shared_ptr<MWidget>& Content, FVector2f Desired, FVector2f Minimum) -> bool;
	class FShaderType;

	// Fixed before the startup window is created, shared by Launch and MainFrame.
	DURINED_API auto UseRetainedEditorRoot() -> bool;
	DURINED_API auto PrepareEditorSurfaceShaders(FShaderMapBase& Map, std::span<const FShaderType* const> Types) -> bool;
}
