#include "NativeAssetEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

#include "RenderingTest.h"
#include "Actors/DirectionalLightActor.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
#endif
}

using FRendererSceneTests = Durin::Testing::FRenderingTest;

TEST_F(FRendererSceneTests, WorldOwnsItsRenderScene)
{
	Durin::FRendererModule RendererModule;
	auto Standalone = RendererModule.CreateScene();
	EXPECT_EQ(Standalone->GetWorld(), nullptr);
	auto* World = Durin::NewObject<Durin::DWorld>();
	ASSERT_TRUE(World->InitWorld({.Renderer = &RendererModule}));
	ASSERT_TRUE(World->GetRenderScene());
	EXPECT_EQ(World->GetRenderScene()->GetWorld(), World);
	Standalone->Release();
	World->CleanupWorld();
	EXPECT_EQ(World->GetRenderScene(), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::FlushRenderingCommands();
}

TEST_F(FRendererSceneTests, RendererShutdownRejectsAnActiveScene)
{
	Durin::FRendererModule Renderer;
	auto Scene = Renderer.CreateScene();
	EXPECT_DEATH_IF_SUPPORTED(Renderer.ShutdownModule(), "");
	Scene->Release();
}

TEST(FStoppedRenderQueueTests, ComponentPublicationRequiresCommandAdmission)
{
	Durin::Testing::FScopedRHIEnvironment Device(Durin::ERHIInitializationMode::Headless);
	ASSERT_FALSE(Durin::IsRenderingThreadRunning());
	EXPECT_DEATH_IF_SUPPORTED({
		Durin::FRendererModule Factory;
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_TRUE(World->InitWorld({.Renderer = &Factory}));
		auto* Level = World->GetPersistentLevel();
		Level->SpawnActor<Durin::ADirectionalLightActor>("RejectedScenePublicationLight"); }, "");
}
