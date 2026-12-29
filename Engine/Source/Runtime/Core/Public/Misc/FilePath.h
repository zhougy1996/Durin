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

	inline auto FilePathToUtf8(const FFilePath& Path) -> std::string
	{
		const auto Bytes = Path.generic_u8string();
		return {reinterpret_cast<const char*>(Bytes.data()), Bytes.size()};
	}
}
