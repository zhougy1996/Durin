#include "Modules/ModuleManager.h"
#include "DynamicUnloadHost.h"

#include "CoreGlobals.h"
#include "Console/ConsoleCommand.h"
#include "HAL/PlatformLTS.h"
#include "Tasks/TaskScheduler.h"

#include <gtest/gtest.h>

namespace Durin::Tests
{
	namespace
	{
		constexpr std::string_view FixtureModuleName = "DynamicUnloadFixture";

		class FTaskSystemGuard
		{
		public:
			FTaskSystemGuard()
			{
				ShutdownTaskScheduler();
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
			}

			~FTaskSystemGuard()
			{
				ShutdownTaskSystem();
			}
		};

		auto GetFixtureInstanceSerial() -> std::optional<uint64>
		{
			return VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
				[](auto& Fixture) { return Fixture.GetInstanceSerial(); });
		}

		auto ExpectFixtureReleased(
			const FModuleManager::FModuleInfoPtr& ModuleInfo) -> void
		{
			ASSERT_NE(ModuleInfo, nullptr);
			EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded(ModuleInfo->ModuleName));
			EXPECT_EQ(nullptr, ModuleInfo->Module);
			EXPECT_EQ(ModuleInfo->Handle, nullptr);
#ifdef _WIN32
			EXPECT_FALSE(IsFixtureImageMapped(ModuleInfo));
#endif
		}
	}

	TEST(FDynamicDllUnloadQualificationTests, FailedStartupCleansPartialInstanceBeforeReleasingImage)
	{
		// No host feature is installed: fixture startup throws before creating its groups.
		auto& Manager = FModuleManager::Get();
		EXPECT_EQ(nullptr, Manager.LoadModule(FName(FixtureModuleName)));
		ExpectFixtureReleased(Manager.FindModule(FName(FixtureModuleName)));
	}

	TEST(FDynamicDllUnloadQualificationTests,
		SafePointUnloadDrainsOwnedAsyncStorageAndReloadsNewInstances)
	{
		FTaskSystemGuard TaskGuard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		FDynamicUnloadHost Host;

		auto HostRegistration =
			Durin::RegisterModularFeature<IDynamicUnloadHostFeature>(Host);
		ASSERT_TRUE(HostRegistration.IsValid());

		auto& Manager = FModuleManager::Get();
		ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr);
		const auto FirstInfo = Manager.FindModule(FName(FixtureModuleName));
		ASSERT_NE(FirstInfo, nullptr);
		ASSERT_TRUE(IsFixtureImageMapped(FirstInfo));
		const auto FirstSerial = GetFixtureInstanceSerial();
		ASSERT_TRUE(FirstSerial.has_value());
		const std::string ConsoleName = std::format("fixture.{}", *FirstSerial);
		EXPECT_TRUE(FConsoleCommandRegistry::Get().Execute(ConsoleName).bSuccess);
		ASSERT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::Startup, *FirstSerial));

		ASSERT_EQ(true, VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
			[](auto& Fixture) { return Fixture.StartWorker([] {}); }));

		// Join before unloading: a completed task can still have a worker-owned reference.
		ShutdownTaskSystem();
		EXPECT_FALSE(Host.HasEvent(EDynamicUnloadFixtureEvent::WorkerResultDestroyed, *FirstSerial));
		ASSERT_TRUE(Manager.UnloadModule(FName(FixtureModuleName)));
		ExpectFixtureReleased(FirstInfo);
		EXPECT_FALSE(VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>([](auto&) {}));
		EXPECT_FALSE(FConsoleCommandRegistry::Get().Execute(ConsoleName).bSuccess);
		const auto Shutdown = Host.EventIndex(EDynamicUnloadFixtureEvent::Shutdown, *FirstSerial);
		const auto Result = Host.EventIndex(EDynamicUnloadFixtureEvent::WorkerResultDestroyed, *FirstSerial);
		const auto Destroyed = Host.EventIndex(EDynamicUnloadFixtureEvent::ModuleDestroyed, *FirstSerial);
		EXPECT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::ModuleDestroyed, *FirstSerial));
		EXPECT_LT(Shutdown, Result);
		EXPECT_LT(Result, Destroyed);
		EXPECT_LT(Host.EventIndex(EDynamicUnloadFixtureEvent::ConsoleCaptureDestroyed, *FirstSerial), Destroyed);
		const auto FirstEventCount = Host.EventCount(*FirstSerial);

		ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr);
		const auto SecondSerial = GetFixtureInstanceSerial();
		ASSERT_TRUE(SecondSerial.has_value());
		EXPECT_GT(*SecondSerial, *FirstSerial);
		EXPECT_TRUE(FConsoleCommandRegistry::Get().Execute(std::format("fixture.{}", *SecondSerial)).bSuccess);
		ASSERT_TRUE(Manager.UnloadModule(FName(FixtureModuleName)));
		ExpectFixtureReleased(Manager.FindModule(FName(FixtureModuleName)));
		EXPECT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::ModuleDestroyed, *SecondSerial));
		EXPECT_EQ(Host.EventCount(*FirstSerial), FirstEventCount);
	}
}
