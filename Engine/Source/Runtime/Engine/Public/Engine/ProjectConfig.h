#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	// Publish project settings on the game thread after mounting content.
	// References to published settings remain valid until the next successful reload.
	ENGINE_API auto ReloadProjectConfig(std::string& OutError) -> bool;
}
