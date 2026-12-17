#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	// ShaderBuild must outlive the last asynchronous material compilation.
	class FMeshShaderEnvironment : public ::testing::Environment
	{
	public:
		auto SetUp() -> void override { FModuleManager::Get().LoadModuleChecked("ShaderBuild"); }
		auto TearDown() -> void override
		{
			ShutdownAssetCompilingManager();
			FModuleManager::Get().ShutdownModule("ShaderBuild");
		}
	};
}
