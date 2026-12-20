#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Register before cache clients so their teardown can finish outstanding I/O.
	class FDerivedDataCacheEnvironment final : public ::testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			ASSERT_TRUE(FModuleManager::Get().LoadModule("DerivedDataCache"));
		}

		auto TearDown() -> void override
		{
			if (FModuleManager::Get().IsModuleLoaded("DerivedDataCache"))
				FModuleManager::Get().UnloadModule("DerivedDataCache", true);
		}
	};
}
