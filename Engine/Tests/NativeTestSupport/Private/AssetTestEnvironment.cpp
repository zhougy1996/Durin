#if defined(DURIN_TEST_WITH_ASSET)
#include "NativeAssetEnvironment.h"
#endif
#if defined(DURIN_TEST_WITH_TASK)
#include "NativeTaskEnvironment.h"
#endif
#if defined(DURIN_TEST_WITH_MODULES)
#include "NativeAssetBuildTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#endif

#include <gtest/gtest.h>

namespace
{
	// GoogleTest tears down in reverse registration order. Keep the owners in one translation unit.
#if defined(DURIN_TEST_WITH_TASK)
	[[maybe_unused]] auto* Tasks = testing::AddGlobalTestEnvironment(new Durin::Testing::FTaskEnvironment);
#endif
#if defined(DURIN_TEST_WITH_ASSET)
	[[maybe_unused]] auto* Assets = testing::AddGlobalTestEnvironment(new Durin::Testing::FAssetEnvironment);
#endif
#if defined(DURIN_TEST_WITH_MODULES)
	class FAssetBuildModuleEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override { Durin::Testing::LoadAssetBuildModulesForTests(); }
		auto TearDown() -> void override { Durin::ShutdownAssetCompilingManager(); }
	};

	[[maybe_unused]] auto* GAssetBuildModuleEnvironment =
		testing::AddGlobalTestEnvironment(new FAssetBuildModuleEnvironment);
#endif
}
