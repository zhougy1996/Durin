#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"

namespace Durin::Mona
{
	// Called on the game thread after ApplicationCore startup; rendering starts separately.
	MONA_API auto InitializeApplication() -> void;
	// Safe before initialization.
	MONA_API auto Shutdown() -> void;

	// Completes the RHI-dependent half of Mona startup after the platform
	// application and its primary native window are available.
	MONA_API auto InitializeRendering() -> void;
	MONA_API auto IsRenderingInitialized() -> bool;
}
