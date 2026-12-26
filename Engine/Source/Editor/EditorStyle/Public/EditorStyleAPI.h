#pragma once

#include "HAL/Platform.h"

#if defined(EDITORSTYLE_EXPORTS)
	#define EDITORSTYLE_API DLLEXPORT
#else
	#define EDITORSTYLE_API DLLIMPORT
#endif
