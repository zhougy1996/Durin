#pragma once

#include "CoreMinimal.h"
#include "NativeRenderingEnvironment.h"
#include "Modules/ModuleManager.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Share a headless device within one suite. Scenes and renderer state stay case-local.
	class FVulkanRenderingTest : public testing::Test
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			FModuleManager::Get().LoadModuleChecked("RenderCore");
			Rendering.emplace(ERHIBackend::Vulkan);
		}

		auto TearDown() -> void override { Rendering->ReleaseRenderer(); }
		static auto TearDownTestSuite() -> void { Rendering.reset(); }

		inline static std::optional<FScopedRenderingEnvironment> Rendering;
	};
}
