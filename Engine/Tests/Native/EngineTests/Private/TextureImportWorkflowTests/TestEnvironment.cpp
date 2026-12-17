#include "NativeAssetBuildEnvironment.h"
#include "NativeTaskEnvironment.h"

namespace
{
	[[maybe_unused]] auto* GameTasks = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FTaskEnvironment({.bGameThreadExecutor = true}));
	[[maybe_unused]] auto* BuildModules = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FAssetBuildModuleEnvironment);
}
