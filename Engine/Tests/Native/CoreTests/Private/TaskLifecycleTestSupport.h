#pragma once

#include "CoreMinimal.h"
#include "NativeTaskEnvironment.h"
#include <gtest/gtest.h>
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	using FSingleWorkerTaskTests = Testing::TTaskTest<1>;
	using FMultiWorkerTaskTests = Testing::FTaskTest;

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
