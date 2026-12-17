#include "NativeAssetBuildTestSupport.h"

#include "Asset/AssetCompilingManager.h"
#include <gtest/gtest.h>

namespace
{
	class FAssetBuildTestEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override { Durin::Testing::LoadAssetBuildModulesForTests(); }
		auto TearDown() -> void override { Durin::ShutdownAssetCompilingManager(); }
	};

	[[maybe_unused]] auto* GAssetBuildTestEnvironment =
		testing::AddGlobalTestEnvironment(new FAssetBuildTestEnvironment);
}
