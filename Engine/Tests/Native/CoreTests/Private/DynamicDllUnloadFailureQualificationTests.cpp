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
#ifdef _WIN32
		constexpr std::string_view FixtureFileName =
			DURIN_RUNTIME_VARIANT "-DynamicUnloadFixture.dll";
#else
		constexpr std::string_view FixtureFileName =
			"lib" DURIN_RUNTIME_VARIANT "-DynamicUnloadFixture.dylib";
#endif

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

		auto LoadFixture(FName LogicalName) -> FModuleManager::FModuleInfoPtr
		{
			auto& Manager = FModuleManager::Get();
			Manager.AddModule(LogicalName, std::string(FixtureFileName));
			if (!Manager.LoadModule(LogicalName)) return nullptr;
			return Manager.FindModule(LogicalName);
		}

		auto InvokeSerial() -> std::optional<uint64>
		{
			const auto Result = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
					[](IDynamicUnloadFixtureFeature& Fixture) {
						return Fixture.GetInstanceSerial();
					});
			return Result;
		}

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

	TEST(FDynamicDllUnloadFailureQualificationTests,
		LiveTasksAndUnsafeUnloadRequestsKeepTheImageMapped)
	{
		FTaskSystemGuard TaskGuard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FFailureHost Host;

		auto HostRegistration =
			Durin::RegisterModularFeature<IDynamicUnloadHostFeature>(Host);
		ASSERT_TRUE(HostRegistration.IsValid());
		auto& Manager = FModuleManager::Get();

		// Check shutdown before any other fixture retains a reference to this image.
		const FName ExitName("DynamicUnloadFixtureExit");
		const auto ExitInfo = LoadFixture(ExitName);
		ASSERT_NE(ExitInfo, nullptr);
		const auto ExitSerial = InvokeSerial();
		ASSERT_TRUE(ExitSerial.has_value());
		ASSERT_TRUE(Manager.UnloadModule(ExitName, true));
		EXPECT_TRUE(Host.HasEvent(EDynamicUnloadFixtureEvent::ModuleDestroyed, *ExitSerial));
		EXPECT_EQ(nullptr, ExitInfo->Module);
		EXPECT_EQ(nullptr, ExitInfo->Handle);
		EXPECT_TRUE(IsMapped(ExitInfo));
		EXPECT_EQ(nullptr, Manager.LoadModule(ExitName));

		const FName WorkerName("DynamicUnloadFixtureWorkerTimeout");
		const auto WorkerInfo = LoadFixture(WorkerName);
		ASSERT_NE(WorkerInfo, nullptr);
		const auto WorkerSerial = InvokeSerial();
		ASSERT_TRUE(WorkerSerial.has_value());
		const auto WorkerStarted = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.StartBlockingWorkerForFailure();
			});
		ASSERT_EQ(true, WorkerStarted);
		ASSERT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::BlockingWorkerEntered, *WorkerSerial));
		EXPECT_THROW(Manager.UnloadModule(WorkerName), std::runtime_error);
		ExpectIncompleteAndMapped(WorkerInfo);
		Host.ReleaseAsync(*WorkerSerial);

		const FName ResultName("DynamicUnloadFixtureRetainedResult");
		const auto ResultInfo = LoadFixture(ResultName);
		ASSERT_NE(ResultInfo, nullptr);
		const auto ResultSerial = InvokeSerial();
		ASSERT_TRUE(ResultSerial.has_value());
		const auto ResultStarted = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.StartRetainedResultForFailure();
			});
		ASSERT_EQ(true, ResultStarted);
		ASSERT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::RetainedResultReady, *ResultSerial));
		EXPECT_THROW(Manager.UnloadModule(ResultName), std::runtime_error);
		ExpectIncompleteAndMapped(ResultInfo);

		const FName WrongThreadName("DynamicUnloadFixtureWrongThread");
		const auto WrongThreadInfo = LoadFixture(WrongThreadName);
		ASSERT_NE(WrongThreadInfo, nullptr);
		bool bWrongThreadUnload = true;
		std::thread WrongThread([&] {
			bWrongThreadUnload = Manager.UnloadModule(WrongThreadName);
		});
		WrongThread.join();
		EXPECT_FALSE(bWrongThreadUnload);
		EXPECT_TRUE(Manager.IsModuleLoaded(WrongThreadName));
		EXPECT_TRUE(IsMapped(WrongThreadInfo));
		EXPECT_TRUE(Manager.UnloadModule(WrongThreadName));

		const FName RecursiveName("DynamicUnloadFixtureRecursive");
		const auto RecursiveInfo = LoadFixture(RecursiveName);
		ASSERT_NE(RecursiveInfo, nullptr);
		const auto RecursiveSerial = InvokeSerial();
		ASSERT_TRUE(RecursiveSerial.has_value());
		const auto Recursive = InvokeFixture(
			[](IDynamicUnloadFixtureFeature& Fixture) {
				return Fixture.RequestRecursiveUnloadForFailure();
			});
		EXPECT_EQ(false, Recursive);
		EXPECT_TRUE(Manager.IsModuleLoaded(RecursiveName));
		EXPECT_TRUE(IsMapped(RecursiveInfo));
		EXPECT_FALSE(Host.HasEvent(
			EDynamicUnloadFixtureEvent::ModuleDestroyed, *RecursiveSerial));
		EXPECT_TRUE(Manager.UnloadModule(RecursiveName));

		// The same reloadable DLL must stay resident when admitted as a process module.
		const FName ProcessName("DynamicUnloadFixtureProcess");
		const std::array ProcessModules{std::pair{ProcessName, RecursiveInfo->FileName}};
		const std::array OrdinaryModules{FName("OrdinaryFixture")};
		const std::array ConflictingModules{ProcessName};
		EXPECT_FALSE(Manager.FreezeModuleLoading(ConflictingModules, ProcessModules));
		const std::array PreRegistered{std::pair{RecursiveName, RecursiveInfo->FileName}};
		EXPECT_FALSE(Manager.FreezeModuleLoading(OrdinaryModules, PreRegistered));
		ASSERT_TRUE(Manager.FreezeModuleLoading(OrdinaryModules, ProcessModules));
		// A known DLL outside the frozen list must not be loaded through ordinary lookup.
		EXPECT_EQ(nullptr, Manager.LoadModule(RecursiveName));
		EXPECT_EQ(nullptr, Manager.LoadProcessModule(OrdinaryModules.front()));
		Manager.AddModule(OrdinaryModules.front(), RecursiveInfo->FileName);
		ASSERT_NE(nullptr, Manager.LoadModule(OrdinaryModules.front()));
		EXPECT_TRUE(Manager.UnloadModule(OrdinaryModules.front()));

		Manager.AddModule(ProcessName, RecursiveInfo->FileName);
		EXPECT_EQ(nullptr, Manager.LoadModule(ProcessName));
		EXPECT_EQ(nullptr, Manager.LoadProcessModule("UnselectedPlugin"));
		ASSERT_NE(nullptr, Manager.LoadProcessModule(ProcessName));
		EXPECT_EQ(Manager.LoadModule(ProcessName), Manager.GetModule(ProcessName));
		EXPECT_FALSE(Manager.UnloadModule(ProcessName));
		EXPECT_TRUE(Manager.IsModuleLoaded(ProcessName));
		EXPECT_TRUE(Manager.UnloadModule(ProcessName, true));
		EXPECT_EQ(nullptr, Manager.LoadModule(ProcessName));

		// Failed modules remain mapped, but their released workers must finish while Host is alive.
		ShutdownTaskSystem();
	}
}
