#pragma once

#include "CoreMinimal.h"
#include "EngineTestEnvironment.h"
#include "Engine/World.h"
#include "DObject/ObjectLifecycle.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "Modules/ModuleTestSupport.h"
#include "DObject/DObjectArray.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FPreviewSceneHarness
	{
	public:
		FPreviewSceneHarness()
			: RendererLifecycle("PreviewRendererTest")
		{
			EXPECT_TRUE(EngineEnv.InitForMaterialTests());
			RendererLifecycle.Start(RendererModule);
			EngineEnv.SetEngine(&Engine);
		}

		~FPreviewSceneHarness()
		{
			EngineEnv.RestoreEngine();
			ShutdownRenderer();
			FlushRenderingCommands();
		}
		auto ShutdownRenderer() -> void
		{
			if (!bRendererStarted) return;
			RendererLifecycle.Shutdown();
			bRendererStarted = false;
		}

		auto GetPreviewWorlds() const -> std::vector<DWorld*>
		{
			std::vector<DWorld*> Worlds;
			for (auto* Child : GDObjectArray.GetObjectsWithOuter(&Engine, EObjectQueryScope::LiveOnly))
			{
				auto* World = Cast<DWorld>(Child);
				if (World && World->GetWorldType() == EWorldType::EditorPreview)
					Worlds.push_back(World);
			}
			return Worlds;
		}

		FRendererModule RendererModule;
		FRenderTestEngine Engine{RendererModule, EWorldType::Game};
		FModuleTestHarness RendererLifecycle;
		FEngineTestEnvironment EngineEnv;
		bool bRendererStarted = true;
	};
}
