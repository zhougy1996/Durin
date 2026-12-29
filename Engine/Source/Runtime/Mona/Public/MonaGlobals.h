#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"

namespace Durin::Mona
{
	// Called on the game thread after ApplicationCore startup; rendering starts separately.
	MONA_API auto InitializeApplication() -> void;
	// Safe before initialization.
	MONA_API auto Shutdown() -> void;

	MONA_API auto IsRenderingInitialized() -> bool;
}
