#include "Misc/StartupFailure.h"

#include "Logging/LogMacros.h"
#include "Logging/Logger.h"
#include "Misc/CoreStd.h"

#if defined(_WIN32)
	#include <Windows.h>
#else
	#include <unistd.h>
#endif

namespace Durin
{
	[[noreturn]] auto ExitProcessImmediately() noexcept -> void
	{
#if defined(_WIN32)
		// The CRT's _Exit runs DLL detach callbacks on Windows. Avoid entering
		// module teardown on the failing thread.
		TerminateProcess(GetCurrentProcess(), EXIT_FAILURE);
#endif
		std::_Exit(EXIT_FAILURE);
	}

	[[noreturn]] auto ExitOnStartupFailure(const char* System, const char* Reason) noexcept -> void
	{
		// Emit a bounded diagnostic even when the logger is unavailable.
		char Message[1024];
		const int Count = std::snprintf(Message, sizeof(Message), "%.128s initialization failed: %.840s\n", System, Reason);
		if (Count > 0)
		{
			const auto Size = static_cast<size_t>(std::min(Count, static_cast<int>(sizeof(Message) - 1)));
#if defined(_WIN32)
			DWORD Written;
			WriteFile(GetStdHandle(STD_ERROR_HANDLE), Message, static_cast<DWORD>(Size), &Written, nullptr);
#else
			(void)::write(STDERR_FILENO, Message, Size);
#endif
		}
		try
		{
			DURIN_ERROR("{} initialization failed: {}", System, Reason);
			FLogger::Get().Flush();
		}
		catch (...) {} // Logging must not prevent process exit.
		ExitProcessImmediately();
	}
}
