#pragma once

#include "Application/TextInputMethod.h"

namespace Durin
{
	auto ResolveTextInput(void* Native) -> std::shared_ptr<ITextInputMethodContext>;
#if defined(_WIN32)
	auto HandleTextInput(void* Native, uint32 Message, uint64 WParam, int64 LParam) -> std::optional<int64>;
#elif defined(__APPLE__)
	auto InstallMacTextInput(void* Native) -> void;
	auto RemoveMacTextInput(void* Native) -> void;
#endif
}
