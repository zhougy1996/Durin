#pragma once

#include "NativeTaskEnvironment.h"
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
		explicit FMeshShaderEnvironment(Testing::FTaskEnvironmentOptions InOptions = {}) : Options(InOptions) {}

		auto SetUp() -> void override
		{
			Tasks.emplace(Options);
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}
		auto TearDown() -> void override
		{
			ShutdownAssetCompilingManager();
			FModuleManager::Get().ShutdownModule("ShaderBuild");
			Tasks.reset();
		}

	private:
		Testing::FTaskEnvironmentOptions Options;
		std::optional<Testing::FScopedTaskEnvironment> Tasks;
	};
}
