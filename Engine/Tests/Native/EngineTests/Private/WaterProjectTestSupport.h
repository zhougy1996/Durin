#pragma once

#include "CoreMinimal.h"
#include "Interfaces/IProjectManager.h"
#include "Misc/Paths.h"
#include "Project/Project.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FWaterProjectEnvironment final : public testing::Environment
	{
	public:
		void SetUp() override
		{
			const auto Project = std::filesystem::path(FPaths::RootDir()) / "Sandbox/Sandbox.dproject";
			const auto Result = InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false});
			ASSERT_TRUE(Result) << Result.error().ToString();
			auto& Manager = IProjectManager::Get();
			ASSERT_TRUE(Manager.PreparePluginStartup()) << Manager.GetLastError();
		}
	};
}
