#pragma once

#include "Misc/FilePath.h"
#include "CoreAPI.h"

namespace Durin
{
	// UTF-8, slash-separated, portable to Windows. No filesystem access.
	CORE_API auto IsPortableRelativePath(std::string_view Path) -> bool;

	// Inspect the entry itself, including dangling links and Windows junctions.
	// A missing path is not a redirect. Other inspection failures set Error.
	CORE_API auto IsFileSystemRedirect(const FFilePath& Path, std::error_code& Error) -> bool;
}
