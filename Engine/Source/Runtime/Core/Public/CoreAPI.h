#pragma once

#include "HAL/PlatformBase.h"

#if defined(CORE_EXPORTS)
    #define CORE_API DLLEXPORT
#else
    #define CORE_API DLLIMPORT
#endif
