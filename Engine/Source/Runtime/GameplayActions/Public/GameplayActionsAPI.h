#pragma once

#include "HAL/Platform.h"

#if defined(GAMEPLAYACTIONS_EXPORTS)
    #define GAMEPLAYACTIONS_API DLLEXPORT
#else
    #define GAMEPLAYACTIONS_API DLLIMPORT
#endif
