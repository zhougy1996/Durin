#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Required platform service for process crash handling.
	auto InstallProcessCrashHandler() -> bool;
	auto PublishProcessCrashRoot(std::string_view SavedDirectory) -> bool;
	auto UninstallProcessCrashHandler() -> void;
}
