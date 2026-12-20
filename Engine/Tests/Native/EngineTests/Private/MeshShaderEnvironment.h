#pragma once

#include "CoreMinimal.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	// ShaderBuild must outlive the last asynchronous material compilation.
	class FMeshShaderEnvironment : public Durin::Testing::FAssetEnvironment
	{
	public:
		explicit FMeshShaderEnvironment(Testing::FTaskEnvironmentOptions InOptions = {}) : Options(InOptions) {}

		auto SetUp() -> void override
		{
			Tasks.emplace(Options);
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}
		auto TearDown() -> void override
		{
			ShutdownAssetCompilingManager();
			FAssetEnvironment::TearDown();
			FModuleManager::Get().UnloadModule("ShaderBuild", true);
			Tasks.reset();
		}

	private:
		Testing::FTaskEnvironmentOptions Options;
		std::optional<Testing::FScopedTaskEnvironment> Tasks;
	};
}
