#pragma once

#include "HAL/Platform.h"

#if defined(GAMEPLAYTAGS_EXPORTS)
    #define GAMEPLAYTAGS_API DLLEXPORT
#else
    #define GAMEPLAYTAGS_API DLLIMPORT
#endif
