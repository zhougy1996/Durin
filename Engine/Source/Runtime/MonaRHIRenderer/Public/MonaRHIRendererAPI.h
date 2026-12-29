#pragma once

#include "HAL/Platform.h"

#if defined(MONARHIRENDERER_EXPORTS)
    #define MONARHIRENDERER_API DLLEXPORT
#else
    #define MONARHIRENDERER_API DLLIMPORT
#endif
