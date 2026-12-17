#include "ProcessCrashServices.h"

#include "WindowsProcessCrashHandler.h"

namespace Durin
{
	auto InstallProcessCrashHandler() -> bool
	{
		return InstallWindowsProcessCrashHandler();
	}

	auto PublishProcessCrashRoot(std::string_view SavedDirectory) -> bool
	{
		return PublishWindowsProcessCrashRoot(SavedDirectory);
	}

	auto UninstallProcessCrashHandler() -> void
	{
		UninstallWindowsProcessCrashHandler();
	}
}
