#include "DynamicUnloadFixtureContract.h"

#include "CoreGlobals.h"
#include "Console/ConsoleCommand.h"
#include "HAL/PlatformLTS.h"
#include "Threading/Task.h"
#include "Threading/TaskConcurrencyLimiter.h"
#include "Threading/ThreadEvent.h"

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
		constexpr std::string_view FixtureModuleName = "DynamicUnloadFixture";

		class FDynamicUnloadHost final : public IDynamicUnloadHostFeature
		{
		public:
			auto GetWorkerCallbacks() -> FDynamicUnloadWorkerCallbacks override
			{
				return {[this](auto Event) { Record(Event); }, [this](uint64 Serial) { WaitForAsyncRelease(Serial); }};
			}

			auto AllocateInstanceSerial() -> uint64 override
			{
				return NextInstanceSerial.fetch_add(1, std::memory_order_relaxed);
			}

			auto Record(FDynamicUnloadFixtureEvent Event) -> void override
			{
				std::lock_guard Lock(Mutex);
				Events.push_back(Event);
				Changed.notify_all();
			}

			auto WaitForAsyncRelease(uint64 InstanceSerial) -> void override
			{
				std::unique_lock Lock(Mutex);
				Changed.wait(Lock, [&] {
					return ReleasedAsyncInstances.contains(InstanceSerial);
				});
			}

			auto WaitFor(
				EDynamicUnloadFixtureEvent Phase,
				uint64 InstanceSerial,
				std::chrono::milliseconds Timeout = std::chrono::seconds(5)) -> bool
			{
				std::unique_lock Lock(Mutex);
				return Changed.wait_for(Lock, Timeout, [&] {
					return std::ranges::any_of(Events, [&](const auto& Event) {
						return Event.Phase == Phase
							&& Event.InstanceSerial == InstanceSerial;
					});
				});
			}

			auto EventIndex(
				EDynamicUnloadFixtureEvent Phase,
				uint64 InstanceSerial) const -> size_t
			{
				std::lock_guard Lock(Mutex);
				const auto It = std::ranges::find_if(Events, [&](const auto& Event) {
					return Event.Phase == Phase
						&& Event.InstanceSerial == InstanceSerial;
				});
				return It == Events.end()
					? std::numeric_limits<size_t>::max()
					: static_cast<size_t>(std::distance(Events.begin(), It));
			}

			auto EventCount(uint64 InstanceSerial) const -> size_t
			{
				std::lock_guard Lock(Mutex);
				return static_cast<size_t>(std::ranges::count_if(
					Events,
					[&](const auto& Event) {
						return Event.InstanceSerial == InstanceSerial;
					}));
			}

		private:
			std::atomic<uint64> NextInstanceSerial = 1;
			mutable std::mutex Mutex;
			std::condition_variable Changed;
			std::vector<FDynamicUnloadFixtureEvent> Events;

			std::unordered_set<uint64> ReleasedAsyncInstances;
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

		auto GetFixtureInstanceSerial() -> std::optional<uint64>
		{
			const auto Result = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
					[](IDynamicUnloadFixtureFeature& Fixture) {
						return Fixture.GetInstanceSerial();
					});
			return Result;
		}

		auto IsFixtureImageMapped(const FModuleManager::FModuleInfoPtr& ModuleInfo)
			-> bool
		{
#ifdef _WIN32
			if (!ModuleInfo) return false;
			const std::wstring FileName =
				std::filesystem::path(ModuleInfo->FileName).filename().wstring();
			return ::GetModuleHandleW(FileName.c_str()) != nullptr;
#elif defined(__APPLE__)
			if (!ModuleInfo) return false;
			void* Handle = dlopen(ModuleInfo->FileName.c_str(), RTLD_LAZY | RTLD_NOLOAD);
			if (!Handle) return false;
			dlclose(Handle);
			return true;
#else
			(void)ModuleInfo;
			return false;
#endif
		}

		auto ExpectFixtureReleased(
			const FModuleManager::FModuleInfoPtr& ModuleInfo) -> void
		{
			ASSERT_NE(ModuleInfo, nullptr);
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
		const auto Info = Manager.FindModule(FName(FixtureModuleName));
		ASSERT_NE(nullptr, Info);
		EXPECT_EQ(EModuleState::LoadFailed, Info->State.load());
		EXPECT_EQ(nullptr, Info->Module);
		EXPECT_EQ(nullptr, Info->ModuleOwner);
		ExpectFixtureReleased(Info);
	}

	TEST(FDynamicDllUnloadQualificationTests,
		SafePointUnloadDrainsOwnedAsyncStorageAndReloadsNewGenerations)
	{
		FTaskSystemGuard TaskGuard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());

		FDynamicUnloadHost Host;

		auto HostRegistration =
			Durin::RegisterModularFeature<IDynamicUnloadHostFeature>(Host);
		ASSERT_TRUE(HostRegistration.IsValid());

		auto& Manager = FModuleManager::Get();
		ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr);
		const auto FirstInfo = Manager.FindModule(FName(FixtureModuleName));
		ASSERT_NE(FirstInfo, nullptr);
		ASSERT_TRUE(IsFixtureImageMapped(FirstInfo));
		const uint64 FirstGeneration = FirstInfo->OwnerGeneration;
		const auto FirstSerial = GetFixtureInstanceSerial();
		ASSERT_TRUE(FirstSerial.has_value());
		const std::string ConsoleName = std::format("fixture.{}", *FirstSerial);
		EXPECT_TRUE(FConsoleCommandRegistry::Get().Execute(ConsoleName).bSuccess);
		ASSERT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::Startup, *FirstSerial));

		const auto Call = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
			[](auto& Fixture) { Fixture.RunSynchronousCall(); });
		ASSERT_TRUE(Call);
		ASSERT_TRUE(Manager.UnloadModule(FName(FixtureModuleName)));
		EXPECT_FALSE(VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>([](auto&) {}));
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::SynchronousExited, *FirstSerial));
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::Shutdown, *FirstSerial));
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::ModuleDestroyed, *FirstSerial));
		ExpectFixtureReleased(FirstInfo);
		EXPECT_FALSE(FConsoleCommandRegistry::Get().Execute(ConsoleName).bSuccess);
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::ConsoleCaptureDestroyed, *FirstSerial));
		EXPECT_LT(Host.EventIndex(EDynamicUnloadFixtureEvent::ConsoleCaptureDestroyed, *FirstSerial),
			Host.EventIndex(EDynamicUnloadFixtureEvent::ModuleDestroyed, *FirstSerial));

		ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr);
		const auto SecondInfo = Manager.FindModule(FName(FixtureModuleName));
		ASSERT_NE(SecondInfo, nullptr);
		const auto SecondSerial = GetFixtureInstanceSerial();
		ASSERT_TRUE(SecondSerial.has_value());
		EXPECT_GT(SecondInfo->OwnerGeneration, FirstGeneration);
		const uint64 SecondGeneration = SecondInfo->OwnerGeneration;
		EXPECT_GT(*SecondSerial, *FirstSerial);
		const auto BeforeResult = Host.EventCount(*SecondSerial);
		Tasks::FTaskEvent Nested("Hold fixture completion");
		auto ErasedResult = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
			[&](auto& Fixture) { return Fixture.LaunchErasedResult(Nested); });
		ASSERT_TRUE(ErasedResult);
		PumpGameThreadDeferredWork();
		EXPECT_FALSE(ErasedResult->IsCompleted());
		EXPECT_NE(Host.EventIndex(EDynamicUnloadFixtureEvent::InlineBodyDestroyed, *SecondSerial),
			std::numeric_limits<size_t>::max());
		Nested.Trigger();
		ASSERT_TRUE(ErasedResult->Wait());
		EXPECT_EQ(Host.EventIndex(EDynamicUnloadFixtureEvent::InlineResultDestroyed, *SecondSerial),
			std::numeric_limits<size_t>::max());
		const uint64 ProducerId = ErasedResult->GetTaskId();
		Tasks::FTask HostDependent = Tasks::LaunchTask("Host observes fixture result", [] {},
			*ErasedResult, Tasks::ETaskThread::GameThread);
		ASSERT_TRUE(HostDependent.Wait());
		FThreadEvent ReleaseSlot;
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Limiter.Push("Hold slot", [&](uint32) { ReleaseSlot.Wait(); });
		Limiter.Push("Release fixture result", [Result = std::move(*ErasedResult)](uint32) mutable {
			Result = {};
		});
		ErasedResult.reset();
		EXPECT_EQ(Host.EventCount(*SecondSerial), BeforeResult + 1);
		ReleaseSlot.Trigger();
		ASSERT_TRUE(Limiter.Wait());
		EXPECT_NE(Host.EventIndex(EDynamicUnloadFixtureEvent::InlineResultDestroyed, *SecondSerial),
			std::numeric_limits<size_t>::max());
		EXPECT_EQ(Host.EventCount(*SecondSerial), BeforeResult + 2);

		// Drop the only external plugin task handle while its GameThread work is still queued.
		auto Detached = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
			[](auto& Fixture) { return Fixture.LaunchErasedResult(); });
		ASSERT_TRUE(Detached && !Detached->IsCompleted());
		Detached.reset();
		EXPECT_EQ(Host.EventCount(*SecondSerial), BeforeResult + 2);
		PumpGameThreadDeferredWork();
		EXPECT_EQ(Host.EventCount(*SecondSerial), BeforeResult + 4);

		const auto Started = VisitOnlyUnloadFeature<IDynamicUnloadFixtureFeature>(
				[](IDynamicUnloadFixtureFeature& Fixture) {
					return Fixture.StartDrainedAsyncChain();
				});
		ASSERT_EQ(true, Started);

		const bool SecondUnload =
			Manager.UnloadModule(FName(FixtureModuleName));
		ASSERT_TRUE(SecondUnload);
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::AsyncPublished, *SecondSerial));
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::AsyncCaptureDestroyed, *SecondSerial));
		EXPECT_TRUE(Host.WaitFor(
			EDynamicUnloadFixtureEvent::ModuleDestroyed, *SecondSerial));
		EXPECT_LT(
			Host.EventIndex(
				EDynamicUnloadFixtureEvent::AsyncCaptureDestroyed,
				*SecondSerial),
			Host.EventIndex(
				EDynamicUnloadFixtureEvent::ModuleDestroyed,
				*SecondSerial));
		ExpectFixtureReleased(SecondInfo);
		EXPECT_EQ(HostDependent.GetDiagnostics().PrerequisiteTaskIds, (std::vector<uint64>{ProducerId}));
		HostDependent = {};

		ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr);
		const auto ThirdInfo = Manager.FindModule(FName(FixtureModuleName));
		ASSERT_NE(ThirdInfo, nullptr);
		const auto ThirdSerial = GetFixtureInstanceSerial();
		ASSERT_TRUE(ThirdSerial.has_value());
		EXPECT_GT(ThirdInfo->OwnerGeneration, SecondGeneration);
		EXPECT_GT(*ThirdSerial, *SecondSerial);
		const bool ThirdUnload =
			Manager.UnloadModule(FName(FixtureModuleName));
		ASSERT_TRUE(ThirdUnload);
		ExpectFixtureReleased(ThirdInfo);

		const size_t FirstEventCount = Host.EventCount(*FirstSerial);
		const size_t SecondEventCount = Host.EventCount(*SecondSerial);
		const size_t ThirdEventCount = Host.EventCount(*ThirdSerial);
		uint64 PreviousGeneration = ThirdInfo->OwnerGeneration;
		uint64 PreviousSerial = *ThirdSerial;
		for (uint32 Cycle = 0; Cycle < 32; ++Cycle)
		{
			ASSERT_NE(Manager.LoadModule(FName(FixtureModuleName)), nullptr)
				<< "stress cycle " << Cycle;
			const auto CycleInfo = Manager.FindModule(FName(FixtureModuleName));
			ASSERT_NE(CycleInfo, nullptr);
			const auto CycleSerial = GetFixtureInstanceSerial();
			ASSERT_TRUE(CycleSerial.has_value());
			EXPECT_GT(CycleInfo->OwnerGeneration, PreviousGeneration);
			EXPECT_GT(*CycleSerial, PreviousSerial);
			PreviousGeneration = CycleInfo->OwnerGeneration;
			PreviousSerial = *CycleSerial;
			const auto CycleUnload =
				Manager.UnloadModule(FName(FixtureModuleName));
			ASSERT_TRUE(CycleUnload) << "stress cycle " << Cycle;
			ExpectFixtureReleased(CycleInfo);
		}
		EXPECT_EQ(Host.EventCount(*FirstSerial), FirstEventCount);
		EXPECT_EQ(Host.EventCount(*SecondSerial), SecondEventCount);
		EXPECT_EQ(Host.EventCount(*ThirdSerial), ThirdEventCount);
	}
}
