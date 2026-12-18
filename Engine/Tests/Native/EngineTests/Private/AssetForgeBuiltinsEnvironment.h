#pragma once

#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FAssetForgeBuiltinsEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override { FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins"); }
	};
}
