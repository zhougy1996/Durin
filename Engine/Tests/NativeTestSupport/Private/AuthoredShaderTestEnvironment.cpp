#include "CoreMinimal.h"

#include "Modules/ModuleManager.h"

#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		class FAuthoredShaderTestEnvironment final : public testing::Environment
		{
		public:
			auto SetUp() -> void override
			{
				FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			}

			auto TearDown() -> void override
			{
				FModuleManager::Get().ShutdownModule("ShaderBuild");
			}
		};

		[[maybe_unused]] testing::Environment* GAuthoredShaderTestEnvironment =
			testing::AddGlobalTestEnvironment(
				new FAuthoredShaderTestEnvironment());
	}
}
