#include "VulkanRenderingTest.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"
#include "StaticMeshRenderPreparationTestSupport.h"

using FRendererSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FRendererSceneVulkanTests, ResourceFreeSceneUpdatesPreserveDirtyStaticCommands)
{
    using namespace Durin;
    auto Data = Tests::Preparation::MakeRenderData();
    EnqueueRenderCommand("InitializeDirtyMesh", [&](FRHICommandListImmediate& Commands) {
        ASSERT_TRUE(Data->InitResources(Commands));
    });
    FlushRenderingCommands();
    FSceneTestOwner Scene;
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9100),
        std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{}), FMatrix(1));
    EnqueueRenderCommand("ResourceFreeSceneUpdates", [&](FRHICommandListImmediate&) {
        Scene->UpdateAllPrimitiveSceneInfos();
        Scene->UpdateAllPrimitiveSceneInfos();
        ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
        const auto Dirty = Scene->UpdateStaticMeshes();
        ASSERT_EQ(Dirty.size(), 1u);
        EXPECT_EQ(Dirty.front(), Scene->GetPrimitiveSceneInfos().front());
        EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
    });
    FlushRenderingCommands();
    Scene.Reset();
    EnqueueRenderCommand("ReleaseDirtyMesh", [&](FRHICommandListImmediate&) { Data->ReleaseResources(); });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, DetachReleasesRepeatedSlotsBeforeFirstSceneUpdate)
{
    using namespace Durin;
    FSceneTestOwner Scene;
    auto Retiring = FMaterialRenderProxy::Create();
    auto Other = FMaterialRenderProxy::Create();
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9103),
        std::make_unique<FStaticMeshSceneProxy>(nullptr, std::vector{Retiring.get(), Other.get(), Retiring.get()}), FMatrix(1));
    FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(9103));
    Retiring.reset();
    EnqueueRenderCommand("CheckPendingMaterialSlots", [&](FRHICommandListImmediate&) {
        Scene->UpdateAllPrimitiveSceneInfos();
        EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
    });
    FlushRenderingCommands();
    Scene.Reset();
    FlushRenderingCommands();
}
