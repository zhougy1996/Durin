#include "Runtime/Launch/Private/MacOS/MacOSProcessCrashHandler.h"

#include "Diagnostics/ProcessCrashContext.h"
#include "Misc/Build.h"
#include "Misc/Version.h"
#include "NativeTestSupport.h"

#include <csignal>
#include <pthread.h>
#include <sys/mman.h>
#include <gtest/gtest.h>

namespace
{
	auto CurrentHandler(int Signal) -> void (*)(int)
	{
		struct sigaction Action{};
		EXPECT_EQ(sigaction(Signal, nullptr, &Action), 0);
		return Action.sa_handler;
	}
}

TEST(FMacOSProcessCrashHandlerTests, RepeatedInstallAndUninstallRestorePriorHandlers)
{
	const auto PreviousSegmentation = CurrentHandler(SIGSEGV);
	const auto PreviousAbort = CurrentHandler(SIGABRT);

	ASSERT_TRUE(Durin::InstallMacOSProcessCrashHandler());
	EXPECT_TRUE(Durin::InstallMacOSProcessCrashHandler());
	EXPECT_NE(CurrentHandler(SIGSEGV), PreviousSegmentation);
	EXPECT_NE(CurrentHandler(SIGABRT), PreviousAbort);

	Durin::UninstallMacOSProcessCrashHandler();
	EXPECT_EQ(CurrentHandler(SIGSEGV), PreviousSegmentation);
	EXPECT_EQ(CurrentHandler(SIGABRT), PreviousAbort);
	Durin::UninstallMacOSProcessCrashHandler();

	ASSERT_TRUE(Durin::InstallMacOSProcessCrashHandler());
	Durin::UninstallMacOSProcessCrashHandler();
	EXPECT_EQ(CurrentHandler(SIGSEGV), PreviousSegmentation);
	EXPECT_EQ(CurrentHandler(SIGABRT), PreviousAbort);
}

TEST(FMacOSProcessCrashHandlerTests, RootPublicationRequiresInstallAndAbsoluteSavedPath)
{
	Durin::UninstallMacOSProcessCrashHandler();
	EXPECT_FALSE(Durin::PublishMacOSProcessCrashRoot("/tmp/durin-not-installed"));
	ASSERT_TRUE(Durin::InstallMacOSProcessCrashHandler());
	EXPECT_FALSE(Durin::PublishMacOSProcessCrashRoot("relative/path"));
	EXPECT_TRUE(Durin::PublishMacOSProcessCrashRoot(
		Durin::Testing::GetTestWorkDirectory().string()));
	Durin::UninstallMacOSProcessCrashHandler();
}

extern "C" void FaultInTestLibrary(volatile char* Page);

// Started only by the external crash qualification driver in a disposable process.
namespace
{
	[[gnu::noinline]] void FaultAtProtectedPage(volatile char* Page)
	{
		*Page = 1;
	}
}

TEST(FMacOSProcessCrashHandlerTests, DISABLED_NativeFault)
{
	const char* Root = std::getenv("DURIN_PROBE_ROOT");
	const char* Mode = std::getenv("DURIN_PROBE_MODE");
	ASSERT_NE(Root, nullptr);
	ASSERT_NE(Mode, nullptr);
	Durin::InitializeProcessCrashContext(DURIN_RUNTIME_VARIANT, DURIN_BUILD_TYPE_STRING, Durin::GetEngineVersionString());
	ASSERT_TRUE(Durin::InstallMacOSProcessCrashHandler());
	ASSERT_TRUE(Durin::PublishMacOSProcessCrashRoot(Root));
	const std::string_view Kind(Mode);
	if (Kind == "abort") std::abort();
	if (Kind == "terminate") std::terminate();
	void* Page = mmap(nullptr, 1, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	ASSERT_NE(Page, MAP_FAILED);
	if (Kind == "module") FaultInTestLibrary(static_cast<volatile char*>(Page));
	auto Fault = [Page, Kind] {
		if (Kind == "unmapped" || Kind == "worker-unmapped")
		{
			ASSERT_EQ(munmap(Page, 1), 0);
		}
		FaultAtProtectedPage(static_cast<volatile char*>(Page));
	};
	if (Kind == "worker" || Kind == "worker-unmapped")
	{
		std::thread([Fault] {
			pthread_setname_np("DurinFaultWorker");
			Fault();
		}).join();
	}
	else
	{
		ASSERT_TRUE(Kind == "main" || Kind == "unmapped");
		Fault();
	}
	FAIL() << "Protected page write returned";
}
