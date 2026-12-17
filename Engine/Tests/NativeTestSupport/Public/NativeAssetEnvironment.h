#pragma once

#include "CoreMinimal.h"
#include "NativeAssetRuntimeTestSupport.h"

namespace Durin::Testing
{
	// The target owns the authored runtime. Cases own mounts, packages and callbacks.
	class FAssetEnvironment : public ::testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			if (!IsFNameInitialized()) FNameInit();
			const auto Result = InitializeAssetRuntime();
			ASSERT_TRUE(Result) << Result.error().ToString();
			bStarted = true;
			InitializeDObjectSystemForTests();
		}

		auto TearDown() -> void override
		{
			if (bStarted) ShutdownAssetRuntime();
			bStarted = false;
		}

	private:
		bool bStarted = false;
	};
}
