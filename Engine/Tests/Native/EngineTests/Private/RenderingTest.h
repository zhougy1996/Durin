#pragma once

#include "CoreMinimal.h"
#include "NativeRenderingEnvironment.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// GoogleTest runs suite setup once per suite name, even for aliases of this fixture.
	// Keep one rendering suite per binary. Multiple aliases would restart the RHI.
	class FRenderingTest : public testing::Test
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			FModuleManager::Get().LoadModuleChecked("RenderCore");
			Rendering.emplace();
		}

		auto TearDown() -> void override { FlushRenderingCommands(); }
		static auto TearDownTestSuite() -> void { Rendering.reset(); }

		inline static std::optional<FScopedRenderingEnvironment> Rendering;
	};
}
