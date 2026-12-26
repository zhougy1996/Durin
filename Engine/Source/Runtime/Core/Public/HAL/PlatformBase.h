#pragma once

// Platform types and visibility macros must be available before services that import Core.
#ifdef _WIN32
	#include "Windows/WindowsPlatform.h"
#elif defined(__APPLE__)
	#include "MacOS/MacOSPlatform.h"
#endif
