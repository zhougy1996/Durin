#pragma once

#include "CoreMinimal.h"

#include "Modules/ModuleManager.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FAuthoredShaderEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}

		auto TearDown() -> void override
		{
			FModuleManager::Get().UnloadModule("ShaderBuild", true);
		}
	};
}
