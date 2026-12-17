#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	auto InstallMacOSProcessCrashHandler() -> bool;
	auto PublishMacOSProcessCrashRoot(std::string_view SavedDirectory) -> bool;
	auto UninstallMacOSProcessCrashHandler() -> void;
}
