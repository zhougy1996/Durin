#pragma once

#include "Logging/Logger.h"
#if defined(_WIN32)
#include "Misc/StringConvert.h"
#include "Windows/WindowsPlatform.h"
#else
#include <unistd.h>
#endif

namespace Durin::Private
{
	// Use a single native stream for both normal and redirected output.
	inline auto WriteLogConsole(ELogConsole Console, ELogLevel Level, std::string_view Line) -> bool
	{
#if defined(_WIN32)
		const HANDLE Handle = GetStdHandle(Console == ELogConsole::Stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
		DWORD Mode;
		if (GetConsoleMode(Handle, &Mode))
		{
			const auto Wide = StringUtils::Utf8ToWide(Line);
			if (Wide.empty() && !Line.empty()) return false;
			CONSOLE_SCREEN_BUFFER_INFO Info{};
			const bool Color = Level >= ELogLevel::Warn && !GetEnvironmentVariableW(L"NO_COLOR", nullptr, 0)
				&& GetConsoleScreenBufferInfo(Handle, &Info);
			if (Color)
			{
				const WORD Ink = FOREGROUND_INTENSITY | FOREGROUND_RED | (Level == ELogLevel::Warn ? FOREGROUND_GREEN : 0);
				SetConsoleTextAttribute(Handle, (Info.wAttributes & 0xfff0) | Ink);
			}
			size_t Offset = 0;
			while (Offset < Wide.size())
			{
				DWORD Written = 0;
				const auto Count = static_cast<DWORD>(std::min<size_t>(Wide.size() - Offset, 16384));
				if (!WriteConsoleW(Handle, Wide.data() + Offset, Count, &Written, nullptr) || !Written) break;
				Offset += Written;
			}
			if (Color) SetConsoleTextAttribute(Handle, Info.wAttributes);
			return Offset == Wide.size();
		}
#else
		const int Handle = Console == ELogConsole::Stdout ? STDOUT_FILENO : STDERR_FILENO;
		std::string Colored;
		if (Level >= ELogLevel::Warn && isatty(Handle) && !std::getenv("NO_COLOR"))
		{
			Colored = std::format("{}{}\033[0m", Level == ELogLevel::Warn ? "\033[33m" : "\033[31m", Line);
			Line = Colored;
		}
#endif
		while (!Line.empty())
		{
#if defined(_WIN32)
			DWORD Written = 0;
			const auto Count = static_cast<DWORD>(std::min<size_t>(Line.size(), 65536));
			if (!WriteFile(Handle, Line.data(), Count, &Written, nullptr) || !Written) return false;
#else
			const auto Written = write(Handle, Line.data(), Line.size());
			if (Written < 0 && errno == EINTR) continue;
			if (Written <= 0) return false;
#endif
			Line.remove_prefix(static_cast<size_t>(Written));
		}
		return true;
	}
}
