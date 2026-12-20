#include "Modules/ModuleManager.h"
#include "DynamicUnloadFixtureContract.h"
#include "Tasks/TaskScheduler.h"

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"

#include <gtest/gtest.h>

#ifdef _WIN32
	#include <Windows.h>
#elif defined(__APPLE__)
	#include <dlfcn.h>
#endif

namespace Durin::Tests
{
	namespace
	{
		class FFailureHost final : public IDynamicUnloadHostFeature
		{
		public:
			auto GetWorkerCallbacks() -> FDynamicUnloadWorkerCallbacks override
			{
				return {[this](auto Event) { Record(Event); }, [this](uint64 Serial) { WaitForAsyncRelease(Serial); }};
			}

			auto AllocateInstanceSerial() -> uint64 override
			{
				return NextSerial.fetch_add(1, std::memory_order_relaxed);
			}

			auto Record(FDynamicUnloadFixtureEvent Event) -> void override
			{
				std::lock_guard Lock(Mutex);
				Events.push_back(Event);
				Changed.notify_all();
			}

			auto WaitForAsyncRelease(uint64 Serial) -> void override
			{
				std::unique_lock Lock(Mutex);
				Changed.wait(Lock, [&] { return AsyncReleases.contains(Serial); });
			}

			auto ReleaseAsync(uint64 Serial) -> void
			{
				std::lock_guard Lock(Mutex);
				AsyncReleases.insert(Serial);
				Changed.notify_all();
			}

			auto WaitFor(EDynamicUnloadFixtureEvent Phase, uint64 Serial) -> bool
			{
				std::unique_lock Lock(Mutex);
				return Changed.wait_for(Lock, std::chrono::seconds(5), [&] {
					return std::ranges::any_of(Events, [&](const auto& Event) {
						return Event.Phase == Phase
							&& Event.InstanceSerial == Serial;
					});
				});
			}

			auto HasEvent(EDynamicUnloadFixtureEvent Phase, uint64 Serial) -> bool
			{
				std::lock_guard Lock(Mutex);
				return std::ranges::any_of(Events, [&](const auto& Event) {
					return Event.Phase == Phase && Event.InstanceSerial == Serial;
				});
			}

		private:
			std::atomic<uint64> NextSerial = 1;
			std::mutex Mutex;
			std::condition_variable Changed;
			std::vector<FDynamicUnloadFixtureEvent> Events;

			std::unordered_set<uint64> AsyncReleases;
		};

		template<typename F>
		auto InvokeFixture(F&& Callable)
		{
			return VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
					std::forward<F>(Callable));
		}

		auto IsMapped(const FModuleManager::FModuleInfoPtr& Info) -> bool
		{
#ifdef _WIN32
			if (!Info) return false;
			const std::wstring FileName =
				std::filesystem::path(Info->FileName).filename().wstring();
			return ::GetModuleHandleW(FileName.c_str()) != nullptr;
#elif defined(__APPLE__)
			if (!Info) return false;
			void* Handle = dlopen(Info->FileName.c_str(), RTLD_LAZY | RTLD_NOLOAD);
			if (!Handle) return false;
			dlclose(Handle);
			return true;
#else
			(void)Info;
			return false;
#endif
		}

		auto ExpectIncompleteAndMapped(
			const FModuleManager::FModuleInfoPtr& Info) -> void
		{
			ASSERT_NE(Info, nullptr);
			EXPECT_EQ(nullptr, FModuleManager::Get().GetModule(Info->ModuleName));
			EXPECT_EQ(nullptr, FModuleManager::Get().LoadModule(Info->ModuleName));
			EXPECT_FALSE(FModuleManager::Get().UnloadModule(Info->ModuleName));
			EXPECT_NE(Info->Handle, nullptr);
			EXPECT_NE(Info->Module, nullptr);
			EXPECT_TRUE(IsMapped(Info));
		}
	}

	// Each irreversible shutdown or failed cleanup needs a fresh process.
	class FDynamicDllUnloadFailureQualificationTests : public ::testing::Test
	{
	protected:
		FFailureHost Host;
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
			ASSERT_TRUE(InitializeTaskScheduler(2));
			ASSERT_TRUE(InitializeGameThreadTaskExecutor());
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
			Host.ReleaseAsync(Serial);
			ShutdownTaskSystem();
		}
	};

	TEST_F(FDynamicDllUnloadFailureQualificationTests, ShutdownDestroysInstanceAndRetainsImage)
	{
		ASSERT_TRUE(Manager.UnloadModule(Name, true));
		EXPECT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::ModuleDestroyed, Serial));
		EXPECT_EQ(nullptr, Info->Module);
		EXPECT_EQ(nullptr, Info->Handle);
		EXPECT_TRUE(IsMapped(Info));
		EXPECT_EQ(nullptr, Manager.LoadModule(Name));
	}

	TEST_F(FDynamicDllUnloadFailureQualificationTests, ActiveWorkerPreventsRelease)
	{
		const auto WorkerStarted = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.StartBlockingWorkerForFailure();
			});
		ASSERT_EQ(true, WorkerStarted);
		ASSERT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::BlockingWorkerEntered, Serial));
		EXPECT_THROW(Manager.UnloadModule(Name), std::runtime_error);
		ExpectIncompleteAndMapped(Info);
	}

	TEST_F(FDynamicDllUnloadFailureQualificationTests, RetainedResultPreventsRelease)
	{
		const auto ResultStarted = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.StartRetainedResultForFailure();
			});
		ASSERT_EQ(true, ResultStarted);
		ASSERT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::RetainedResultReady, Serial));
		EXPECT_THROW(Manager.UnloadModule(Name), std::runtime_error);
		ExpectIncompleteAndMapped(Info);
	}

	TEST_F(FDynamicDllUnloadFailureQualificationTests, UnsafeRequestsLeaveModuleReadyForSafeUnload)
	{
		bool bWrongThreadUnload = true;
		std::thread WrongThread([&] {
			bWrongThreadUnload = Manager.UnloadModule(Name);
		});
		WrongThread.join();
		EXPECT_FALSE(bWrongThreadUnload);
		EXPECT_TRUE(Manager.IsModuleLoaded(Name));
		EXPECT_TRUE(IsMapped(Info));

		const auto Recursive = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.RequestRecursiveUnloadForFailure();
			});
		EXPECT_EQ(false, Recursive);
		EXPECT_TRUE(Manager.IsModuleLoaded(Name));
		EXPECT_TRUE(IsMapped(Info));
		EXPECT_FALSE(Host.HasEvent(EDynamicUnloadFixtureEvent::Shutdown, Serial));
		EXPECT_FALSE(Host.HasEvent(
			EDynamicUnloadFixtureEvent::ModuleDestroyed, Serial));
		ASSERT_TRUE(Manager.UnloadModule(Name));
		EXPECT_FALSE(IsMapped(Info));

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
		ASSERT_NE(nullptr, Manager.LoadProcessModule(ProcessName));
		EXPECT_EQ(Manager.LoadModule(ProcessName), Manager.GetModule(ProcessName));
		EXPECT_FALSE(Manager.UnloadModule(ProcessName));
		EXPECT_TRUE(Manager.IsModuleLoaded(ProcessName));
		EXPECT_TRUE(Manager.UnloadModule(ProcessName, true));
		EXPECT_EQ(nullptr, Manager.LoadModule(ProcessName));
	}
}
