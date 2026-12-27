#pragma once

#include "CoreMinimal.h"

#include "Engine/EngineGlobals.h"

namespace Durin::LevelEditor
{
	auto GetStableEditorFrameTiming() -> const FEngineFrameTiming&;
	// Returns the frame interval from the shared stable timing snapshot.
	auto GetStableEditorFrameTimeMilliseconds() -> float;
	// Returns the frame rate from the shared stable timing snapshot.
	auto GetStableEditorFramesPerSecond() -> float;
} // namespace Durin::LevelEditor
