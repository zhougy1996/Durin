#pragma once

#include "EngineAPI.h"

namespace Durin
{
	// Startup joins the required jobs. Render-thread reloads keep the current map available.
	ENGINE_API void CompileGlobalShaderMap();
}
