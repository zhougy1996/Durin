#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "NativeRenderingThreadEnvironment.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Register after the task and shader environments so the queue joins first.
	class FRenderingThreadEnvironment final : public ::testing::Environment
	{
	public:
		FRenderingThreadEnvironment()
		{
			// GoogleTest owns the listener across repeated environment setups.
			::testing::UnitTest::GetInstance()->listeners().Append(new FCommandFlushListener);
		}

		auto SetUp() -> void override
		{
			FModuleManager::Get().LoadModuleChecked("RenderCore");
			Thread.emplace();
		}

		auto TearDown() -> void override { Thread.reset(); }

	private:
		class FCommandFlushListener final : public ::testing::EmptyTestEventListener
		{
			auto OnTestEnd(const ::testing::TestInfo&) -> void override { FlushRenderingCommands(); }
		};

		std::optional<FScopedRenderingThread> Thread;
	};

	// Mixed targets limit the queue to suites that need it.
	class FRenderingThreadTest : public ::testing::Test
	{
	protected:
		static auto SetUpTestSuite() -> void { Thread.emplace(); }
		static auto TearDownTestSuite() -> void { Thread.reset(); }
		auto TearDown() -> void override { FlushRenderingCommands(); }

	private:
		inline static std::optional<FScopedRenderingThread> Thread;
	};
}
