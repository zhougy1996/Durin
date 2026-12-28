#include "EngineTestEnvironment.h"
#include "RenderingTest.h"
#include "Actors/VolumetricCloudActor.h"
#include "DObject/Package.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/DObjectGlobals.h"
#include "RendererModule.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "RenderingThread.h"
#include "Scene.h"

using FRendererSceneTests = Durin::Testing::FRenderingTest;

namespace
{
	class FCloudContractEngine final : public Durin::DEngine
	{
	public:
		FCloudContractEngine()
			: DEngine(Durin::FObjectInitializer::Get())
		{
		}
	};

	struct FCloudObservation
	{
		bool bHasActive = false;
		Durin::FVolumetricCloudSceneSnapshot Active;
		size_t Count = 0;
	};

	auto ObserveClouds(const Durin::FSceneInterface& SceneInterface)
		-> FCloudObservation
	{
		const auto& Scene = static_cast<const Durin::FScene&>(SceneInterface);
		auto Result = std::make_shared<FCloudObservation>();
		Durin::EnqueueRenderCommand("ObserveVolumetricCloud",
			[&Scene, Result](Durin::FRHICommandListImmediate&) {
				Result->bHasActive =
					Scene.GetActiveVolumetricCloud_RenderThread(Result->Active);
				Result->Count = Scene.GetVolumetricCloudCount_RenderThread();
			}
		);
		Durin::FlushRenderingCommands();
		return *Result;
	}
}

TEST_F(FRendererSceneTests, ComponentRegistrationPublishesCompleteIneligibleReplacementAndRemoval)
{
	Durin::FRendererModule Factory;
	FCloudContractEngine Engine;
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Engine);
	auto* World = Durin::NewObject<Durin::DWorld>(&Engine, "CloudContractWorld");
	EXPECT_TRUE(World->InitWorld({.Renderer = &Factory}));
	auto* Scene = static_cast<Durin::FScene*>(World->GetRenderScene());
	Engine.SetWorld(World);
	auto* Actor = World->SpawnActor<Durin::AVolumetricCloudActor>("Cloud");
	auto* Component = Actor->GetVolumetricCloudComponent();
	Component->RegisterComponent();
	auto Observation = ObserveClouds(*Scene);
	EXPECT_EQ(Observation.Count, 1u);
	EXPECT_FALSE(Observation.bHasActive);
	Component->SetPriority(50);
	Observation = ObserveClouds(*Scene);
	EXPECT_EQ(Observation.Count, 1u);
	Actor->SetActorHiddenInGame(true);
	EXPECT_EQ(ObserveClouds(*Scene).Count, 1u);
	Component->UnregisterComponent();
	EXPECT_EQ(ObserveClouds(*Scene).Count, 0u);

	Engine.SetWorld(nullptr);
	World->CleanupWorld();
	Durin::FlushRenderingCommands();
	EngineEnv.Reset();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
