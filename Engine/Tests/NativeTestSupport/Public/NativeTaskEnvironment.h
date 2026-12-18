#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/RunnableThread.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	struct FTaskEnvironmentOptions
	{
		uint32 Workers = 2;
		bool bGameThreadExecutor = false;
	};

	// Declare before consumers so they drain before the owner joins workers.
	class FScopedTaskEnvironment final
	{
	public:
		explicit FScopedTaskEnvironment(FTaskEnvironmentOptions Options = {})
		{
			if (!GIsGameThreadIdInitialized || !IsInGameThread())
				throw std::runtime_error("Task environment requires the registered game thread.");
			if (!Options.Workers)
				throw std::invalid_argument("Task environment requires an explicit worker count.");

			// Match InitializeTaskScheduler(uint32), including the background-only single worker.
			const uint32 Foreground = std::min(2u, Options.Workers - 1);
			const FTaskSchedulerConfig Requested{
				.NumForegroundWorkers = Foreground,
				.NumBackgroundWorkers = Options.Workers - Foreground};
			if (const auto Live = GetTaskSchedulerConfig())
			{
				if (!IsTaskSchedulerRunning() ||
					Live->NumForegroundWorkers != Requested.NumForegroundWorkers ||
					Live->NumBackgroundWorkers != Requested.NumBackgroundWorkers ||
					Live->OversubscriptionRatio != Requested.OversubscriptionRatio)
					throw std::runtime_error(std::format(
						"Incompatible task scheduler (foreground/background/ratio): requested {}/{}/{}, active {}/{}/{}.",
						Requested.NumForegroundWorkers, Requested.NumBackgroundWorkers, Requested.OversubscriptionRatio,
						Live->NumForegroundWorkers, Live->NumBackgroundWorkers, Live->OversubscriptionRatio));
				// The game executor can only be detached by shutting down the scheduler.
				if (Options.bGameThreadExecutor && !IsGameThreadAcceptingTasks())
					throw std::runtime_error("The owning Task environment must enable the game-thread executor.");
				return;
			}

			if (!InitializeTaskScheduler(Requested))
				throw std::runtime_error("Task environment could not start the scheduler.");
			if (Options.bGameThreadExecutor && !InitializeGameThreadTaskExecutor())
			{
				ShutdownTaskScheduler();
				throw std::runtime_error("Task environment could not attach the game-thread executor.");
			}
			bOwned = true;
		}

		~FScopedTaskEnvironment()
		{
			if (bOwned) ShutdownTaskScheduler();
		}

		FScopedTaskEnvironment(const FScopedTaskEnvironment&) = delete;
		auto operator=(const FScopedTaskEnvironment&) -> FScopedTaskEnvironment& = delete;

	private:
		bool bOwned = false;
	};

	class FTaskEnvironment : public ::testing::Environment
	{
	public:
		explicit FTaskEnvironment(FTaskEnvironmentOptions InOptions = {}) : Options(InOptions) {}

		auto SetUp() -> void override { ASSERT_NO_THROW(Scheduler.emplace(Options)); }
		auto TearDown() -> void override { Scheduler.reset(); }

	private:
		FTaskEnvironmentOptions Options;
		std::optional<FScopedTaskEnvironment> Scheduler;
	};

	class FGameThreadTaskEnvironment final : public FTaskEnvironment
	{
	public:
		FGameThreadTaskEnvironment() : FTaskEnvironment({.bGameThreadExecutor = true}) {}
	};

	// Mixed targets keep scheduler-free suites on the default Core host.
	template<uint32 Workers = FTaskEnvironmentOptions{}.Workers, bool bGameThreadExecutor = false>
	class TTaskTest : public ::testing::Test
	{
	public:
		static auto SetUpTestSuite() -> void { Environment.SetUp(); }
		static auto TearDownTestSuite() -> void { Environment.TearDown(); }

	private:
		inline static FTaskEnvironment Environment{FTaskEnvironmentOptions{
			.Workers = Workers, .bGameThreadExecutor = bGameThreadExecutor}};
	};

	using FTaskTest = TTaskTest<>;
}
