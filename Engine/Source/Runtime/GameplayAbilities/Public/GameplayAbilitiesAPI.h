#pragma once

#include "HAL/Platform.h"

#if defined(GAMEPLAYABILITIES_EXPORTS)
    #define GAMEPLAYABILITIES_API DLLEXPORT
#else
    #define GAMEPLAYABILITIES_API DLLIMPORT
#endif
