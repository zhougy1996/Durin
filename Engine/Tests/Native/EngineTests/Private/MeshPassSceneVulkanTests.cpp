#include "VulkanRenderingTest.h"
#include "MeshDrawCommandTestSupport.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialShaderMap.h"
#include "Tasks/TaskScheduler.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialBindingSchema.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RenderingThread.h"
#include "SceneInfo.h"
#include "SceneTestAccess.h"
#include "Renderers/GPUSceneRendering.h"
#include "Rendering/StaticMeshSceneProxy.h"

using FRendererSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;


namespace
{
    // Each test owns the data borrowed by its commands; no process-wide fixture state.
    struct FStoredCommandSource
    {
        Durin::RendererPrivate::FMeshPassShaderBindings Pipeline;
        Durin::FPreparedStaticMeshDraw Draw{.Command = std::make_shared<Durin::FMeshDrawDescription>(), .StaticMeshIndex = 0};
        explicit FStoredCommandSource(Durin::RendererPrivate::EMeshPipelinePass Pass)
            : Pipeline(Pass, {.VertexDeclaration = new FTestMeshDeclaration}) {}
        auto Key(const Durin::FPrimitiveSceneInfo& Owner) const -> Durin::RendererPrivate::FCachedMeshDrawCommandStorage::FKey
        { return Durin::RendererPrivate::FCachedMeshDrawCommandStorage::MakeKey(Draw, {.StaticMeshes = Owner.GetStaticMeshes()}, Pipeline); }
        auto MakeCommand() const -> Durin::RendererPrivate::FMeshDrawCommand
        {
            using namespace Durin; using namespace RendererPrivate;
            FMeshDrawCommand Command; Command.bFinalized = true; Command.bCached = true;
            Command.CachedPipelineId = Pipeline.GetPipelineId();
            return Command;
        }
    };
}

TEST_F(FRendererSceneVulkanTests, StaticCommandsAreBorrowedUntilFamilyRecordingEnds)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    EnqueueRenderCommand("StaticDrawSelection", [&](FRHICommandListImmediate&) {
        constexpr auto Pass = EMeshPipelinePass::Forward;
        FStoredCommandSource DrawSource(Pass);
        FPrimitiveSceneInfo Source(FPrimitiveComponentId(1),
            std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene.Get());
        Source.AddStaticMeshes();
        const auto Key = DrawSource.Key(Source);
        FCachedMeshDrawCommandStorage Cache;
        const auto Published = Cache.Publish(Key, DrawSource.MakeCommand(), Source);
        ASSERT_TRUE(Published);
        {
            FParallelMeshDrawCommandPass First(Pass);
            First.AddCachedMeshDrawCommand(*Cache.GetCommand(Published), {});
            ASSERT_EQ(First.GetMeshDrawCommands().size(), 1u);
            const auto* Command = First.GetMeshDrawCommands().front().Command;
            ASSERT_EQ(Command, Cache.GetCommand(Published));
            {
                FParallelMeshDrawCommandPass Second(Pass);
                Second.AddCachedMeshDrawCommand(*Cache.GetCommand(Published), {});
                ASSERT_EQ(Second.GetMeshDrawCommands().front().Command, Command);
            }
            EXPECT_EQ(First.GetMeshDrawCommands().front().Command, Command);
        }
        Cache.Reset();
        EXPECT_FALSE(Cache.FindCachedCommand(Key, Source));
        const auto Replacement = Cache.Publish(Key, DrawSource.MakeCommand(), Source);
        EXPECT_EQ(Cache.FindCachedCommand(Key, Source), Replacement);
    });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, RepublishingStaticMeshesInvalidatesBorrowedBindings)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    EnqueueRenderCommand("RepublishStaticMeshes", [&](FRHICommandListImmediate& Commands) {
        auto Source = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(1), std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene.Get());
        Source->AddStaticMeshes();
        auto Storage = FUniformBuffer::Create();
        auto& Uniform = *Storage;
        Uniform.Update(Commands, FByteBuffer(16));
        const TRefCountPtr<FRHIResource> ObservedBuffer(Uniform.GetRange().Buffer);
        const auto InitialReferences = ObservedBuffer->GetRefCount();
        constexpr auto Pass = EMeshPipelinePass::Forward;
        FStoredCommandSource DrawSource(Pass);
        auto Draw = DrawSource.MakeCommand();
        Draw.VertexBindings.Parameters.push_back({Uniform.GetRange().Buffer});
        const auto Key = DrawSource.Key(*Source);
        FCachedMeshDrawCommandStorage Cache;
        const auto Cached = Cache.Publish(Key, std::move(Draw), *Source);
        ASSERT_TRUE(Cache.FindCachedCommand(Key, *Source));
        EXPECT_EQ(ObservedBuffer->GetRefCount(), InitialReferences);
        Source->AddStaticMeshes();
        EXPECT_EQ(ObservedBuffer->GetRefCount(), InitialReferences);
        EXPECT_EQ(Cache.Num(), 0u); EXPECT_FALSE(Cache.FindCachedCommand(Key, *Source));
    });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, ResourceFreeSceneUpdatesPreserveDirtyStaticCommands)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9100),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1));
    FlushRenderingCommands();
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
}

TEST_F(FRendererSceneVulkanTests, DetachReleasesRepeatedSlotsBeforeFirstSceneUpdate)
{
    using namespace Durin;
    using namespace RendererPrivate;
    FSceneTestOwner Scene;
    auto Retiring = FMaterialRenderProxy::Create();
    auto Other = FMaterialRenderProxy::Create();
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9103),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector{Retiring.get(), Other.get(), Retiring.get()}), FMatrix(1));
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

TEST_F(FRendererSceneVulkanTests, StructuralMaterialPublicationInvalidatesOnlyPrimitivesUsingThatProxy)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    auto A = FMaterialRenderProxy::Create(), B = FMaterialRenderProxy::Create();
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9101),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector{A.get()}), FMatrix(1));
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9102),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector{B.get()}), FMatrix(1));
    FlushRenderingCommands();
    EnqueueRenderCommand("MaterialSceneInvalidation", [&](FRHICommandListImmediate& Commands) {
        Scene->UpdateAllPrimitiveSceneInfos();
        auto& DrawLists = Scene->GetCachedMeshDrawCommands(Commands, {});
        const auto& Primitives = Scene->GetPrimitiveSceneInfos(); ASSERT_EQ(Primitives.size(), 2u);
        FStoredCommandSource DrawSource(EMeshPipelinePass::Forward);
        auto Key = DrawSource.Key(*Primitives[0]);
        const auto OtherKey = DrawSource.Key(*Primitives[1]);
        const auto FirstInfo = DrawLists.Publish(Key, DrawSource.MakeCommand(), *Primitives[0]);
        const auto OtherInfo = DrawLists.Publish(OtherKey, DrawSource.MakeCommand(), *Primitives[1]);
        ASSERT_TRUE(FirstInfo && OtherInfo);
        const FMeshDrawDescriptionCache::FKey PreparationKey{1};
        auto Description = std::make_shared<FMeshDrawDescription>();
        DrawLists.MeshPreparation.Store(PreparationKey, Description);
        ASSERT_EQ(DrawLists.MeshPreparation.Find(PreparationKey, Description->Material.get(), Description->MaterialRenderProxy), Description);
        auto Program = std::make_shared<FMaterialShaderMap>();
        auto& Expressions = Program->CompilationOutput.UniformExpressionSet;
        const FMaterialFieldKey Amount(std::string_view("Amount"));
        Expressions.ActiveParameters.push_back({Amount, EMaterialParameterType::Scalar});
        const auto Layout = CompileMaterialLayout(Expressions.ActiveParameters);
        ASSERT_TRUE(Layout);
        Expressions.Layout = Layout.Layout;
        Durin::Testing::InstallTestShaderMap_RenderThread(*A, Program);
        EXPECT_FALSE(DrawLists.GetCommand(FirstInfo)); EXPECT_TRUE(DrawLists.GetCommand(OtherInfo));
        EXPECT_EQ(DrawLists.Num(), 1u);
        EXPECT_FALSE(DrawLists.MeshPreparation.Find(PreparationKey, Description->Material.get(), Description->MaterialRenderProxy));
        Scene->UpdateStaticMeshes();
        Key = DrawSource.Key(*Primitives[0]);
        const auto RebuiltInfo = DrawLists.Publish(Key, DrawSource.MakeCommand(), *Primitives[0]);
        ASSERT_TRUE(RebuiltInfo);
        A->UpdateParameter_RenderThread(0, 0.5f);
        EXPECT_TRUE(DrawLists.GetCommand(RebuiltInfo)); EXPECT_TRUE(DrawLists.GetCommand(OtherInfo));
        A->InvalidateUniformExpressionCache_RenderThread();
        EXPECT_EQ(DrawLists.FindCachedCommand(Key, *Primitives[0]), RebuiltInfo);
        auto Replacement = std::make_shared<FMaterialShaderMap>();
        Replacement->CompilationOutput.UniformExpressionSet.Layout = CompileMaterialLayout({}).Layout;
        ASSERT_NE(Replacement->GetUniformExpressionSet().Layout.Identity, Expressions.Layout.Identity);
        Durin::Testing::InstallTestShaderMap_RenderThread(*A, Replacement);
        EXPECT_FALSE(DrawLists.GetCommand(RebuiltInfo));
        EXPECT_FALSE(DrawLists.FindCachedCommand(Key, *Primitives[0]));
        EXPECT_EQ(DrawLists.FindCachedCommand(OtherKey, *Primitives[1]), OtherInfo);
        Scene->UpdateStaticMeshes();
        Key = DrawSource.Key(*Primitives[0]);
        const auto AfterRecreation = DrawLists.Publish(Key, DrawSource.MakeCommand(), *Primitives[0]);
        ASSERT_TRUE(AfterRecreation);
        A->ReleaseRHI();
        EXPECT_FALSE(DrawLists.GetCommand(AfterRecreation)); EXPECT_TRUE(DrawLists.GetCommand(OtherInfo));
        DrawLists.Reset();
    });
    FlushRenderingCommands();
    Scene.Reset();
    FlushRenderingCommands();
    A = nullptr; B = nullptr;
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, PreparationCacheFollowsSceneAndGenerationLifetime)
{
    using namespace Durin;
    FSceneTestOwner SceneA, SceneB;
    const FPrimitiveComponentId Id(19);
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*SceneA, Id,
        std::make_unique<FStaticMeshSceneProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1));
    const FMeshDrawDescriptionCache::FKey Key{1};
    std::weak_ptr<const FMeshDrawDescription> Lifetime;
    EnqueueRenderCommand("PopulateScenePreparation", [&](FRHICommandListImmediate& Commands) {
        SceneA->UpdateAllPrimitiveSceneInfos();
        auto& A = SceneA->GetCachedMeshDrawCommands(Commands, {}).MeshPreparation;
        auto& B = SceneB->GetCachedMeshDrawCommands(Commands, {}).MeshPreparation;
        auto Description = std::make_shared<FMeshDrawDescription>();
        Lifetime = Description;
        A.Store(Key, Description);
        EXPECT_FALSE(B.Find(Key, Description->Material.get(), Description->MaterialRenderProxy));
        B.Store(Key, Description);
        FRenderResourceGeneration Changed;
        ++Changed.Manual;
        EXPECT_EQ(SceneB->GetCachedMeshDrawCommands(Commands, Changed).MeshPreparation.Num(), 0u);
        EXPECT_EQ(A.Find(Key, Description->Material.get(), Description->MaterialRenderProxy), Description);
    });
    FlushRenderingCommands();
    ASSERT_FALSE(Lifetime.expired());
    FSceneInterfaceTestAccess::RemovePrimitiveProxy(*SceneA, Id);
    FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*SceneA);
    EXPECT_TRUE(Lifetime.expired());

    EnqueueRenderCommand("PopulateSceneForRelease", [&](FRHICommandListImmediate& Commands) {
        auto Description = std::make_shared<FMeshDrawDescription>();
        Lifetime = Description;
        SceneA->GetCachedMeshDrawCommands(Commands, {}).MeshPreparation.Store(Key, std::move(Description));
    });
    FlushRenderingCommands();
    ASSERT_FALSE(Lifetime.expired());
    SceneA.Reset();
    FlushRenderingCommands();
    EXPECT_TRUE(Lifetime.expired());
}
