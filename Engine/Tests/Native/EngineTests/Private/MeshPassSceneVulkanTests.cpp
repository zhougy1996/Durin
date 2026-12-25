#include "CachedCommandTestAccess.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialParameterCollection.h"
#include "Rendering/StaticMeshBatchPublication.h"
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
    auto PublishForward(Durin::FPrimitiveSceneInfo& Owner, const Durin::RendererPrivate::FGraphicsMinimalPipelineStateRef& Pipeline,
        Durin::RendererPrivate::FMeshDrawCommand Command = {})
    {
        using namespace Durin::RendererPrivate;
        Command.bFinalized = Command.bCached = true;
        FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(EMeshPipelinePass::Forward));
        return FCachedCommandTestAccess::Store(Owner, Pipeline, std::move(Command));
    }
}

TEST_F(FRendererSceneVulkanTests, SceneResetSkipsRetiredPrimitivesBeforePackedRemoval)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    AddStaticCommandTestPrimitives(*Scene, 2);
    constexpr auto Pass = EMeshPipelinePass::Forward;
    FGraphicsMinimalPipelineStateId State;
    EnqueueRenderCommand("ShareSceneCommand", [&](FRHICommandListImmediate&) {
        const auto Owners = Scene->UpdateStaticMeshes();
        ASSERT_EQ(Owners.size(), 2u);
        const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
        State = Pipeline.GetId();
        const auto A = PublishForward(*Owners[0], Pipeline);
        const auto B = PublishForward(*Owners[1], Pipeline);
        ASSERT_NE(A.StateBucketId, INDEX_NONE);
        EXPECT_EQ(A, B);
    });
    FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(1));
    EnqueueRenderCommand("ResetBeforePackedRemoval", [&](FRHICommandListImmediate&) {
        const auto& Packed = Scene->GetPrimitiveSceneInfos();
        ASSERT_EQ(Packed.size(), 2u);
        EXPECT_FALSE(Packed[0]->GetScene());
        auto* Live = Packed[1];
        EXPECT_TRUE(State.Resolve());
        EXPECT_TRUE(Scene->SelectStaticCommand(*Live, *Live->GetStaticMeshes(), 0, Pass).Command);
        Scene->ResetCachedMeshDrawCommands();
        EXPECT_FALSE(State.Resolve());
        Scene->UpdateAllPrimitiveSceneInfos();
        ASSERT_EQ(Packed.size(), 1u);
        EXPECT_EQ(Packed.front(), Live);
        const auto Dirty = Scene->UpdateStaticMeshes();
        ASSERT_EQ(Dirty.size(), 1u);
        EXPECT_EQ(Dirty.front(), Live);
        EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
    });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, RepublishingStaticMeshesInvalidatesBorrowedBindings)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    AddStaticCommandTestPrimitives(*Scene, 1);
    EnqueueRenderCommand("RepublishStaticMeshes", [&](FRHICommandListImmediate& Commands) {
        auto* Source = Scene->GetPrimitiveSceneInfos().front();
        auto Storage = FUniformBuffer::Create();
        auto& Uniform = *Storage;
        Uniform.Update(Commands, FByteBuffer(16));
        const TRefCountPtr<FRHIResource> ObservedBuffer(Uniform.GetRange().Buffer);
        const auto InitialReferences = ObservedBuffer->GetRefCount();
        constexpr auto Pass = EMeshPipelinePass::Forward;
        FMeshDrawCommand Draw;
        Draw.VertexBindings.Parameters.push_back({Uniform.GetRange().Buffer});
        const auto List = Source->GetStaticMeshes();
        const auto Cached = PublishForward(*Source, AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}}),
            std::move(Draw));
        ASSERT_TRUE(Cached);
        ASSERT_EQ(Scene->SelectStaticCommand(*Source, *List, 0, Pass).Source, Cached);
        EXPECT_EQ(ObservedBuffer->GetRefCount(), InitialReferences);
        Source->AddStaticMeshes();
        EXPECT_EQ(ObservedBuffer->GetRefCount(), InitialReferences);
        EXPECT_FALSE(Scene->SelectStaticCommand(*Source, *List, 0, Pass).Command);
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
    EnqueueRenderCommand("MaterialSceneInvalidation", [&](FRHICommandListImmediate&) {
        Scene->UpdateAllPrimitiveSceneInfos();
        const auto& Primitives = Scene->GetPrimitiveSceneInfos(); ASSERT_EQ(Primitives.size(), 2u);
        auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
        const auto FirstInfo = PublishForward(*Primitives[0], Pipeline);
        const auto OtherInfo = PublishForward(*Primitives[1], Pipeline);
        ASSERT_TRUE(FirstInfo && OtherInfo);
        auto Select = [&](size_t Index) {
            const auto& Owner = *Primitives[Index];
            return Scene->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
        };
        auto Program = std::make_shared<FMaterialShaderMap>();
        auto& Expressions = Program->CompilationOutput.UniformExpressionSet;
        const FMaterialFieldKey Amount(std::string_view("Amount"));
        Expressions.ActiveParameters.push_back({Amount, EMaterialParameterType::Scalar});
        const auto Layout = CompileMaterialLayout(Expressions.ActiveParameters);
        ASSERT_TRUE(Layout);
        Expressions.Layout = Layout.Layout;
        Durin::Testing::InstallTestShaderMap_RenderThread(*A, Program);
        EXPECT_FALSE(Select(0).Command); EXPECT_TRUE(Select(1).Command);
        Scene->UpdateStaticMeshes();
        const auto RebuiltInfo = PublishForward(*Primitives[0], Pipeline);
        ASSERT_TRUE(RebuiltInfo);
        A->UpdateParameter_RenderThread(0, 0.5f);
        EXPECT_TRUE(Select(0).Command); EXPECT_TRUE(Select(1).Command);
        A->InvalidateUniformExpressionCache_RenderThread();
        EXPECT_EQ(Select(0).Source, RebuiltInfo);
        auto Replacement = std::make_shared<FMaterialShaderMap>();
        Replacement->CompilationOutput.UniformExpressionSet.Layout = CompileMaterialLayout({}).Layout;
        ASSERT_NE(Replacement->GetUniformExpressionSet().Layout.Identity, Expressions.Layout.Identity);
        Durin::Testing::InstallTestShaderMap_RenderThread(*A, Replacement);
        EXPECT_FALSE(Select(0).Command);
        EXPECT_EQ(Select(1).Source, OtherInfo);
        Scene->UpdateStaticMeshes();
        const auto AfterRecreation = PublishForward(*Primitives[0], Pipeline);
        ASSERT_TRUE(AfterRecreation);
        A->ReleaseRHI();
        EXPECT_FALSE(Select(0).Command); EXPECT_TRUE(Select(1).Command);
        FGraphicsMinimalPipelineStateId State = Pipeline.GetId();
        Pipeline = {};
        EXPECT_TRUE(State.Resolve());
        Durin::Testing::InstallTestShaderMap_RenderThread(*B, Replacement);
        EXPECT_FALSE(Select(1).Command);
        EXPECT_FALSE(State.Resolve());
    });
    FlushRenderingCommands();
    Scene.Reset();
    FlushRenderingCommands();
    A = nullptr; B = nullptr;
    FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, DefaultCollectionRetiresBorrowedCommandsOnlyWhenBindingChanges)
{
    using namespace Durin; using namespace RendererPrivate;
    TStrongObjectPtr<DMaterialParameterCollection> Collection(NewObject<DMaterialParameterCollection>());
    const auto Id = FGuid::NewGuid();
    std::vector<FMaterialParameterCollectionDeclaration> Fields{
        {.Id = Id, .Name = FName("Amount"), .Type = EMaterialParameterType::Scalar}};
    ASSERT_TRUE(Collection->SetDeclarations(Fields));
    FSceneTestOwner Scene;
    AddStaticCommandTestPrimitives(*Scene, 1);
    const auto Select = [&] {
        auto& Owner = *Scene->GetPrimitiveSceneInfos().front();
        return Scene->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
    };
    const auto BindDefault = [&] {
        const auto Layout = Collection->BuildLayout();
        ASSERT_TRUE(Layout);
        EnqueueRenderCommand("BindDefaultCollection", [&](FRHICommandListImmediate&) {
            auto& Owner = *Scene->GetPrimitiveSceneInfos().front();
            auto Map = std::make_shared<FMaterialShaderMap>();
            Map->CompilationOutput.UniformExpressionSet.CollectionLayouts.push_back(*Layout);
            auto Material = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
            Material->SetRenderingThreadShaderMap(Map, {}, false);
            Owner.GetStaticMeshes()->Meshes.front().MaterialInputs =
                std::make_shared<FStaticMeshBatchInputs>(FStaticMeshBatchInputs{.Material = Material});
            const auto Range = DMaterialParameterCollection::FindDefaultResource(*Layout);
            ASSERT_TRUE(Range.Buffer);
            FMeshDrawCommand Draw;
            Draw.FragmentBindings.Parameters.push_back({Range.Buffer});
            ASSERT_TRUE(PublishForward(Owner, AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}}),
                std::move(Draw)));
            ASSERT_TRUE(Select().Command);
        });
        FlushRenderingCommands();
    };
    BindDefault();
    ASSERT_TRUE(Collection->SetDefaultValue(Id, FVector4(1, 0, 0, 0)));
    const auto Layout = Collection->BuildLayout();
    ASSERT_TRUE(Layout);
    EnqueueRenderCommand("InspectDefaultValueUpdate", [&](FRHICommandListImmediate&) {
        const auto* Draw = Select().Command;
        ASSERT_TRUE(Draw);
        EXPECT_EQ(Draw->FragmentBindings.Parameters.front().Resource,
            DMaterialParameterCollection::FindDefaultResource(*Layout).Buffer);
    });
    FlushRenderingCommands();

    Fields.push_back({.Id = FGuid::NewGuid(), .Name = FName("Tint"), .Type = EMaterialParameterType::Vector});
    ASSERT_TRUE(Collection->SetDeclarations(Fields));
    EnqueueRenderCommand("InspectDefaultReplacement", [&](FRHICommandListImmediate&) {
        EXPECT_FALSE(Select().Command);
    });
    FlushRenderingCommands();
    BindDefault();
    auto* Retired = Collection.Get();
    Collection.Reset();
    MarkAsGarbage(Retired);
    CollectGarbage(EObjectFlags::Standalone);
    EnqueueRenderCommand("InspectDefaultRemoval", [&](FRHICommandListImmediate&) {
        EXPECT_FALSE(Select().Command);
    });
    FlushRenderingCommands();
}
