#pragma once

#include "CoreMinimal.h"
#include "EngineTestEnvironment.h"
#include "Engine/World.h"
#include "DObject/ObjectLifecycle.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "Engine/Actor.h"
#include "Components/StaticMeshComponent.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FRenderSceneHarness
	{
	public:
		FRenderSceneHarness()
		{
			EXPECT_TRUE(EngineEnv.InitForMaterialTests());
			EngineEnv.SetEngine(&Engine);
			World = NewObject<DWorld>(&Engine, "MaterialTestWorld");
			EXPECT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			AddToRoot(World.Get());
			Engine.SetWorld(World.Get());
		}

		~FRenderSceneHarness()
		{
			Engine.SetWorld(nullptr);
			if (World)
			{
				World->CleanupWorld();
				FlushRenderingCommands();
				RemoveFromRoot(World.Get());
				MarkObjectHierarchyAsGarbage(World.Get());
				World = nullptr;
			}
			EngineEnv.Reset();
			// Retire world children while their stack-owned engine outer is still alive.
			CollectGarbage(EObjectFlags::Standalone);
		}

		auto CreateStaticMeshComponent(FName Name)
			-> DStaticMeshComponent*
		{
			AActor* Actor = World->SpawnActor<AActor>(
				FName(std::format("{}Owner", Name.ToString())));
			return Actor
				? Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(
					DStaticMeshComponent::StaticClass(), Name))
				: nullptr;
		}

		FRendererModule Renderer;
		FRenderTestEngine Engine{Renderer, EWorldType::Game};
		TObjectPtr<DWorld> World;
		FEngineTestEnvironment EngineEnv;
	};
}
