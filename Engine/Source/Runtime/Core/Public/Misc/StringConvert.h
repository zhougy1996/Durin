#pragma once

#include "Misc/CoreStd.h"
#include "Containers/ContainersFwd.h"

#include "CoreAPI.h"
#include "Misc/CoreTypes.h"

namespace Durin::StringUtils
{
	// Validate Unicode scalar values. U+0000 is valid in length-delimited text.
	[[nodiscard]] CORE_API auto IsValidUtf8(std::string_view Text) -> bool;

	[[nodiscard]] inline auto IsValidUtf8WithoutNulls(std::string_view Text) -> bool
	{
		return !Text.contains('\0') && IsValidUtf8(Text);
	}

	CORE_API auto WideToUtf8(std::wstring_view WideStr) -> std::string;

	CORE_API auto Utf8ToWide(std::string_view Utf8Str) -> std::wstring;

	CORE_API auto CodepointToUtf8(uint32 Codepoint) -> std::string;

	[[nodiscard]] CORE_API auto IsHex(std::string_view Value, std::optional<size_t> ExpectedLength = std::nullopt) -> bool;

	[[nodiscard]] CORE_API auto BytesToHex(FByteView Bytes) -> std::string;

	[[nodiscard]] CORE_API auto SanitizeFileName(std::string_view Value, std::string_view Fallback = "File") -> std::string;

	CORE_API auto HexToBytes(std::string_view Hex, FMutableByteView OutBytes) -> void;
}
