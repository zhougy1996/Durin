#pragma once

#include "Misc/AssertionMacros.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Declare before the test's thread or device so it drains before scheduler shutdown.
	class FScopedTestTaskScheduler final
	{
	public:
		explicit FScopedTestTaskScheduler(uint32 Workers = 2)
			: bOwned(!IsTaskSchedulerRunning())
		{
			if (bOwned) require(InitializeTaskScheduler(Workers));
		}

		~FScopedTestTaskScheduler()
		{
			if (bOwned) ShutdownTaskScheduler();
		}

		FScopedTestTaskScheduler(const FScopedTestTaskScheduler&) = delete;
		auto operator=(const FScopedTestTaskScheduler&) -> FScopedTestTaskScheduler& = delete;

	private:
		bool bOwned;
	};

	// Executables with a single scheduler configuration share one lifetime.
	class FTaskSchedulerEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override { ASSERT_TRUE(InitializeTaskScheduler(2)); }
		auto TearDown() -> void override { ShutdownTaskScheduler(); }
	};

	// Mixed executables isolate scheduler-free and single-worker tests by suite.
	template<uint32 Workers>
	class TTaskSchedulerTest : public ::testing::Test
	{
	public:
		static auto SetUpTestSuite() -> void
		{
			ASSERT_FALSE(IsTaskSchedulerRunning());
			ASSERT_TRUE(InitializeTaskScheduler(Workers));
		}
		static auto TearDownTestSuite() -> void { ShutdownTaskScheduler(); }
	};
}
