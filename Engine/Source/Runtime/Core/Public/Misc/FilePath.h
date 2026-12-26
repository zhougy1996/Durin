#pragma once

#include "Misc/CoreStd.h"

namespace Durin
{
	// Physical filesystem path; not an asset identity or a mounted virtual path.
	using FFilePath = std::filesystem::path;

	// Narrow path input is UTF-8 even when the native filesystem uses a different encoding.
	inline auto FilePathFromUtf8(std::string_view Text) -> FFilePath
	{
		return FFilePath(std::u8string(Text.begin(), Text.end()));
	}
}
