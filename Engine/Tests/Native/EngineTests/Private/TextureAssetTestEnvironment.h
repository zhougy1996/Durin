#pragma once

#include "CoreMinimal.h"

#include "NativeAssetBuildTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "EngineTestSupport.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FTextureAssetTestEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			Durin::Testing::LoadAssetBuildModulesForTests();
			InitializeDObjectSystem();
			InitializeAssetCompilingManager();
		}

		auto TearDown() -> void override
		{
			ShutdownAssetCompilingManager();
		}
	};

	inline testing::Environment* GTextureAssetTestEnvironment =
		testing::AddGlobalTestEnvironment(new FTextureAssetTestEnvironment);
}
