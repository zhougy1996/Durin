#pragma once

#include "HAL/Platform.h"

#if defined(__APPLE__)
#include <dlfcn.h>
#endif

namespace Durin::Detail
{
	// Borrow an optional data export from the main executable only.
	inline auto FindExecutableSymbol(const char* Name) -> const void*
	{
#if defined(_WIN32)
		return reinterpret_cast<const void*>(::GetProcAddress(::GetModuleHandleW(nullptr), Name));
#else
		return dlsym(RTLD_MAIN_ONLY, Name);
#endif
	}
}
