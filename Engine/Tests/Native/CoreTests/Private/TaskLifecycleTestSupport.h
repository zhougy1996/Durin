#pragma once

#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	class FTaskCloseTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			ShutdownTaskScheduler();
		}
		auto TearDown() -> void override { ShutdownTaskScheduler(); }
	};
}
