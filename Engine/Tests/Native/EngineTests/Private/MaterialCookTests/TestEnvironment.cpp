#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

#include "RenderingThreadTest.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Full cooks need the renderer's fixed shader inventory alongside material programs.
	class FMaterialCookRendererEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override
		{
			FModuleManager::Get().LoadModuleChecked("TextureCompressor");
			Lifecycle.emplace("MaterialCookRenderer").Start(Renderer);
		}

		auto TearDown() -> void override
		{
			if (Lifecycle) Lifecycle->Shutdown();
			Lifecycle.reset();
		}

		FRendererModule Renderer;
		std::optional<FModuleTestHarness> Lifecycle;
	};

	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment,
		FAuthoredShaderEnvironment, FRenderingThreadEnvironment, FMaterialCookRendererEnvironment> Environments;
}
