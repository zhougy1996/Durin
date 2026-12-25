#pragma once

#include "CoreMinimal.h"
#include "ApplicationCoreAPI.h"

namespace Durin::Clipboard
{
	// UTF-8 text on the application thread, during the ApplicationCore lease.
	APPLICATIONCORE_API auto Copy(const std::string& Text) -> bool;
	APPLICATIONCORE_API auto Paste() -> std::optional<std::string>;
}
