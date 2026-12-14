#pragma once

#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	class FTaskSchedulerTestScope
	{
	public:
		FTaskSchedulerTestScope() { ShutdownTaskScheduler(); }
		~FTaskSchedulerTestScope() { ShutdownTaskScheduler(); }
	};

	class FTaskCloseTests : public testing::Test
	{
		FTaskSchedulerTestScope Scheduler;
	};
}
