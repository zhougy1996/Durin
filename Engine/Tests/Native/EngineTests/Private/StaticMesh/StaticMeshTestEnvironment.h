#pragma once

#include "NativeAssetRuntimeTestSupport.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "CoreMinimal.h"

#include "NativeAssetBuildTestSupport.h"
#include "EngineTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"

#include <gtest/gtest.h>

namespace
{
	// Keeps material-proxy publications admitted for the complete static-mesh test target.
	class FStaticMeshTestEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			Tasks.emplace();
			Durin::Testing::LoadAssetBuildModulesForTests();
			Durin::Testing::InitializeAssetSystemForTests();
			Durin::InitializeAssetCompilingManager();
			Durin::FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
			ASSERT_FALSE(Durin::IsRenderingThreadRunning());
			RenderQueue.emplace();
		}

		auto TearDown() -> void override
		{
			if (RenderQueue) Durin::FlushRenderingCommands();
			RenderQueue.reset();
			Durin::ShutdownAssetCompilingManager();
			Tasks.reset();
		}

	private:
		std::optional<Durin::Testing::FScopedTaskEnvironment> Tasks;
		std::optional<Durin::Testing::FScopedRenderingThread> RenderQueue;
	};

	[[maybe_unused]] testing::Environment* GStaticMeshTestEnvironment =
		testing::AddGlobalTestEnvironment(new FStaticMeshTestEnvironment);
}
