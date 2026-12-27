#pragma once

#include "Modules/ModuleManager.h"
#include "Shader/ShaderData.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	// These processes must stay on the cooked path, including failed loads and retries.
	class FCookedMaterialShaderScope
	{
	public:
		auto Start(const std::filesystem::path& Root) -> FShaderOperationResult
		{
			CheckRuntimeModules();
			const auto Result = InitializeShaderData(FShaderDataConfiguration::Cooked(Root));
			CheckRuntimeModules();
			return Result;
		}

		~FCookedMaterialShaderScope()
		{
			CheckRuntimeModules();
			ShutdownShaderData();
		}

		static auto CheckRuntimeModules() -> void
		{
			auto& Modules = FModuleManager::Get();
			EXPECT_FALSE(Modules.IsModuleLoaded("ShaderBuild"));
#if !DURIN_WITH_EDITOR
			EXPECT_FALSE(Modules.IsModuleLoaded("DerivedDataCache"));
#endif
		}
	};
}
