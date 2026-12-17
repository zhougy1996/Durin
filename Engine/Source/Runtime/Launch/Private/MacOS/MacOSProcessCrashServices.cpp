#include "ProcessCrashServices.h"

#include "MacOSProcessCrashHandler.h"

namespace Durin
{
	auto InstallProcessCrashHandler() -> bool
	{
		return InstallMacOSProcessCrashHandler();
	}

	auto PublishProcessCrashRoot(std::string_view SavedDirectory) -> bool
	{
		return PublishMacOSProcessCrashRoot(SavedDirectory);
	}

	auto UninstallProcessCrashHandler() -> void
	{
		UninstallMacOSProcessCrashHandler();
	}
}
