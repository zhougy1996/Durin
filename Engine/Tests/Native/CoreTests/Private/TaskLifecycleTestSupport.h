#pragma once

#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	class FTaskSchedulerTestScope
	{
	public:
		FTaskSchedulerTestScope()
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			ShutdownTaskScheduler();
		}
		~FTaskSchedulerTestScope() { ShutdownTaskScheduler(); }
	};

	class FTaskCloseTests : public testing::Test
	{
		FTaskSchedulerTestScope Scheduler;
	};
}
