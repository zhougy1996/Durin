#include "Modules/ModuleManager.h"
#include "DynamicUnloadHost.h"
#include "Threading/ThreadEvent.h"
#include "Tasks/TaskScheduler.h"

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"

#include <gtest/gtest.h>

namespace Durin::Tests
{
	namespace
	{
		template<typename F>
		auto InvokeFixture(F&& Callable)
		{
			return VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
					std::forward<F>(Callable));
		}
	}

	// Each irreversible shutdown or failed cleanup needs a fresh process.
	class FDynamicDllUnloadFailureQualificationTests : public ::testing::Test
	{
	protected:
		FDynamicUnloadHost Host;
		FThreadEvent Entered, Release;
		FModularFeatureRegistration HostRegistration;
		FModuleManager& Manager = FModuleManager::Get();
		const FName Name{"DynamicUnloadFixture"};
		FModuleManager::FModuleInfoPtr Info;
		uint64 Serial = 0;

		auto SetUp() -> void override
		{
			ShutdownTaskScheduler();
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			HostRegistration = Durin::RegisterModularFeature<IDynamicUnloadHostFeature>(Host);
			ASSERT_TRUE(HostRegistration.IsValid());
			ASSERT_NE(Manager.LoadModule(Name), nullptr);
			Info = Manager.FindModule(Name);
			ASSERT_NE(Info, nullptr);
			const auto Instance = InvokeFixture([](auto& Fixture) { return Fixture.GetInstanceSerial(); });
			ASSERT_TRUE(Instance);
			Serial = *Instance;
		}

		auto TearDown() -> void override
		{
			Release.Trigger();
			ShutdownTaskSystem();
		}
	};

	TEST_F(FDynamicDllUnloadFailureQualificationTests, ActiveWorkerPreventsRelease)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_EQ(true, InvokeFixture([this](auto& Fixture) {
			return Fixture.StartWorker([this] {
				Entered.Trigger();
				Release.Wait();
			});
		}));
		ASSERT_TRUE(Entered.WaitFor(5));
		EXPECT_THROW(Manager.UnloadModule(Name), std::runtime_error);
		EXPECT_EQ(nullptr, Manager.GetModule(Name));
		EXPECT_EQ(nullptr, Manager.LoadModule(Name));
		EXPECT_FALSE(Manager.UnloadModule(Name));
		EXPECT_NE(Info->Handle, nullptr);
		EXPECT_NE(Info->Module, nullptr);
		EXPECT_TRUE(IsFixtureImageMapped(Info));
	}

	TEST_F(FDynamicDllUnloadFailureQualificationTests, ReloadableImageStaysResidentAsAPlugin)
	{
		// Target the loaded module while the feature visitor is still on the stack.
		EXPECT_EQ(false, InvokeFixture([&](auto&) { return Manager.UnloadModule(Name); }));
		EXPECT_TRUE(Manager.IsModuleLoaded(Name));
		EXPECT_TRUE(IsFixtureImageMapped(Info));
		EXPECT_FALSE(Host.HasEvent(EDynamicUnloadFixtureEvent::Shutdown, Serial));
		EXPECT_FALSE(Host.HasEvent(
			EDynamicUnloadFixtureEvent::ModuleDestroyed, Serial));
		ASSERT_TRUE(Manager.UnloadModule(Name));
		ASSERT_FALSE(IsFixtureImageMapped(Info));

		// The same reloadable DLL must stay resident when admitted as a process module.
		const FName ProcessName("DynamicUnloadFixtureProcess");
		const std::filesystem::path FixturePath(std::u8string(Info->FileName.begin(), Info->FileName.end()));
		const std::array ConflictingModules{std::pair{FName("Core"), FixturePath}};
		EXPECT_FALSE(Manager.RegisterPluginPaths(ConflictingModules));
		const std::array PreRegistered{std::pair{Name, FixturePath}};
		EXPECT_FALSE(Manager.RegisterPluginPaths(PreRegistered));
		const std::array ProcessModules{std::pair{ProcessName, FixturePath}};
		ASSERT_TRUE(Manager.RegisterPluginPaths(ProcessModules));
		EXPECT_FALSE(Manager.RegisterPluginPaths(ProcessModules));
		EXPECT_EQ(nullptr, Manager.LoadProcessModule("Core"));
		EXPECT_EQ(nullptr, Manager.LoadModule(ProcessName));
		EXPECT_EQ(nullptr, Manager.LoadProcessModule("UnselectedPlugin"));
		auto* Plugin = Manager.LoadProcessModule(ProcessName);
		ASSERT_NE(nullptr, Plugin);
		const auto PluginInfo = Manager.FindModule(ProcessName);
		ASSERT_NE(nullptr, PluginInfo);
		const auto PluginSerial = InvokeFixture([](auto& Fixture) { return Fixture.GetInstanceSerial(); });
		ASSERT_TRUE(PluginSerial);
		ASSERT_NE(*PluginSerial, Serial);
		EXPECT_EQ(Plugin, Manager.LoadModule(ProcessName));
		EXPECT_FALSE(Manager.UnloadModule(ProcessName));
		EXPECT_EQ(Plugin, Manager.GetModule(ProcessName));

		ASSERT_TRUE(Manager.UnloadModule(ProcessName, true));
		EXPECT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::ModuleDestroyed, *PluginSerial));
		EXPECT_EQ(nullptr, PluginInfo->Module);
		EXPECT_EQ(nullptr, PluginInfo->Handle);
		EXPECT_TRUE(IsFixtureImageMapped(PluginInfo));
		EXPECT_EQ(nullptr, Manager.LoadModule(ProcessName));
	}
}
