#include <gtest/gtest.h>
#include "Modules/ModuleTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	namespace
	{
		class FTaskSystemGuard
		{
		public:
			~FTaskSystemGuard() { ShutdownTaskScheduler(); }
		};

		class FModuleWithWorker final : public IModuleInterface
		{
		public:
			explicit FModuleWithWorker(FThreadEvent& InStarted)
				: Started(InStarted) {}
			auto StartupModule() -> void override
			{
				Worker = Tasks::Launch("ModuleOwnedWorker", [this]() {
					Started.Trigger();
					while (!Cancellation.IsCanceled()) std::this_thread::yield();
				});
			}
			auto SupportsDynamicReloading() const -> bool override { return true; }
			auto ShutdownModule() -> void override
			{
				Cancellation.Cancel();
				Worker.Wait();
				Worker = {};
			}
		private:
			FThreadEvent& Started;
			Tasks::FCancellationToken Cancellation;
			Tasks::FTask Worker;
		};
	}

	TEST(FModuleOwnedAsyncShutdownTests, ModuleCancelsAndWaitsForItsOwnWorker)
	{
		FTaskSystemGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started;
		ASSERT_NE(nullptr, FModuleTestHarness::InstallStartedModule(
			"ManagedAsyncCancel", std::make_unique<FModuleWithWorker>(Started)));
		ASSERT_TRUE(Started.WaitFor(1.0));
		EXPECT_TRUE(FModuleManager::Get().UnloadModule("ManagedAsyncCancel"));
		EXPECT_EQ(EModuleState::Unloaded, FModuleManager::Get().FindModule("ManagedAsyncCancel")->State.load());
	}
}
