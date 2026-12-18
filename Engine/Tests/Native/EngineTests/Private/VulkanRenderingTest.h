#pragma once

#include "CoreMinimal.h"
#include "NativeRenderingEnvironment.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Share the headless device and lazy renderer. Finish each case's queued scene releases.
	class FVulkanRenderingTest : public testing::Test
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			FModuleManager::Get().LoadModuleChecked("RenderCore");
			Rendering.emplace(ERHIBackend::Vulkan);
		}

		auto TearDown() -> void override { FlushRenderingCommands(); }
		static auto TearDownTestSuite() -> void { Rendering.reset(); }

		inline static std::optional<FScopedRenderingEnvironment> Rendering;
	};
}
