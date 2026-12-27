#include "Renderers/InstanceCullingLoadBalancer.h"
#include "RHIBufferUploadData.h"
#include "RenderingThreadTest.h"
#include "MeshDrawCommandTestSupport.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialShaderMap.h"
#include "Tasks/TaskScheduler.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/ViewRenderTelemetry.h"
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

#include <gtest/gtest.h>

using FRendererSceneContractTests = Durin::Testing::FRenderingThreadTest;

TEST_F(FRendererSceneContractTests, MeshPassRegistration)
{
	using namespace Durin; using namespace RendererPrivate;
	constexpr auto Path = EShadingPath::Deferred;
	for (size_t Index = 0; Index < MeshPassSlotCount; ++Index)
	{
		const auto Pass = static_cast<EMeshPipelinePass>(Index);
		const auto Flags = FPassProcessorManager::GetPassFlags(Path, Pass);
#if !DURIN_WITH_EDITOR
		if (Pass == EMeshPipelinePass::HitProxy)
		{
			EXPECT_EQ(Flags, EMeshPassFlags::None);
			EXPECT_EQ(FPassProcessorManager::GetPSOCollectorIndex(Path, Pass), INDEX_NONE);
			continue;
		}
#endif
		ASSERT_TRUE(EnumHasAnyFlags(Flags, EMeshPassFlags::CachedMeshCommands));
		const auto Processor = FPassProcessorManager::CreateMeshPassProcessor(Path, Pass);
		EXPECT_EQ(Processor->GetPass(), Pass);
		const auto CollectorIndex = FPassProcessorManager::GetPSOCollectorIndex(Path, Pass);
		if (Pass == EMeshPipelinePass::HitProxy)
		{
			EXPECT_EQ(CollectorIndex, INDEX_NONE);
			continue;
		}
		ASSERT_GE(CollectorIndex, 0);
		ASSERT_LT(CollectorIndex, FPSOCollectorCreateManager::GetPSOCollectorCount(Path));
		EXPECT_EQ(Processor->PSOCollectorIndex, CollectorIndex);
		const auto Create = FPSOCollectorCreateManager::GetCreateFunction(Path, CollectorIndex);
		ASSERT_TRUE(Create);
		const auto Collector = Create();
		ASSERT_TRUE(Collector);
		EXPECT_EQ(Collector->PSOCollectorIndex, CollectorIndex);
	}
}


TEST(InstanceCullingLoadBalancer, SplitsRangesAndCoalescesAdjacentItems)
{
    using namespace Durin;
    FInstanceCullingLoadBalancer Balancer;
    Balancer.Add(10, 5, 0);
    Balancer.Add(15, 130, 0);
    ASSERT_EQ(Balancer.GetBatches().size(), 3u);
    ASSERT_EQ(Balancer.GetItems().size(), 3u);
    EXPECT_EQ(Balancer.GetItems()[0].GetNumInstances(), 64u);
    EXPECT_EQ(Balancer.GetItems()[2].GetInstanceDataOffset(), 138u);
    EXPECT_EQ(Balancer.GetItems()[2].GetNumInstances(), 7u);
    Balancer = {};
    Balancer.Add(10, 5, 0);
    Balancer.Add(15, 60, 1);
    for (uint32 I = 0; I < 63; ++I) Balancer.Add(200 + 2 * I, 1, I + 2);
    Balancer.Add(FInstanceCullingLoadBalancer::OffsetLimit - 1, 1, 65);
    ASSERT_EQ(Balancer.GetBatches().size(), 3u);
    EXPECT_EQ(Balancer.GetBatches()[0].GetNumItems(), 2u);
    EXPECT_EQ(Balancer.GetBatches()[1].GetNumItems(), 64u);
    EXPECT_EQ(Balancer.GetBatches()[2].GetNumItems(), 1u);
    uint32 Candidate = 0;
    for (const auto Batch : Balancer.GetBatches())
    {
        ASSERT_LE(Batch.GetFirstItem() + Batch.GetNumItems(), Balancer.GetItems().size());
        for (const auto Item : Balancer.GetItems().subspan(Batch.GetFirstItem(), Batch.GetNumItems()))
        {
            EXPECT_EQ(Item.GetBatchPrefix(), Candidate % 64);
            EXPECT_LE(Item.GetBatchPrefix() + Item.GetNumInstances(), 64u);
            for (uint32 I = 0; I < Item.GetNumInstances(); ++I, ++Candidate)
            {
                const uint32 Expected = Candidate < 65 ? 10 + Candidate : Candidate < 128
                    ? 200 + 2 * (Candidate - 65) : FInstanceCullingLoadBalancer::OffsetLimit - 1;
                EXPECT_EQ(Item.GetInstanceDataOffset() + I, Expected);
                EXPECT_EQ(Item.GetPayload(), Candidate < 5 ? 0u : Candidate < 65 ? 1u : Candidate - 63);
            }
        }
    }
    EXPECT_EQ(Candidate, 129u);
}

TEST_F(FRendererSceneContractTests, UnCulledFillRestartsPrefixesAndRetainsOnlySceneIds)
{
    using namespace Durin;
    using FBalancer = FInstanceCullingLoadBalancer;
    FUnCulledInstanceLoadBalancer Singles;
    for (uint32 I = 0; I < 65; ++I) Singles.AddSingle(200 - 2 * I);
    std::vector<std::vector<uint32>> Views;
    Views.push_back(Singles.TakeIds());
    FUnCulledInstanceLoadBalancer Second;
    for (uint32 I = 0; I < 7; ++I) Second.AddSingle(FBalancer::OffsetLimit - 1 - I);
    Views.push_back(Second.TakeIds());
    auto Upload = FRHIBufferUploadData::TakeSegments<uint32, FBalancer::FPackedItem, FUnCulledInstanceLoadBalancer::FillItems>(std::move(Views));
    std::array<FBalancer::FPackedItem, 72> Items{};
    ASSERT_EQ(Upload->GetSize(), sizeof(Items));
    Upload->CopyTo(Items.data());
    for (uint32 I = 0; I < Items.size(); ++I)
    {
        EXPECT_EQ(Items[I].GetInstanceDataOffset(), I < 65 ? 200 - 2 * I : FBalancer::OffsetLimit - 1 - (I - 65));
        EXPECT_EQ(Items[I].GetBatchPrefix(), I < 65 ? I % 64 : I - 65);
        EXPECT_EQ(Items[I].GetNumInstances(), 1u);
        EXPECT_EQ(Items[I].GetPayload(), 0u);
    }
}

TEST_F(FRendererSceneContractTests, TranslucentCommandSortUsesSectionCenterOrWorldBounds)
{
	using namespace Durin;
	FSceneView View;
	View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::ViewDepth;
	View.ViewMatrix = FMatrix(1.0);
	const auto Transform = Math::TranslationMatrix(FVector3{5.0, 0.0, 0.0});
	const FVector3 Center{10.0, 0.0, 0.0};
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, FVector3{2.0, 0.0, 0.0}), 7.0);
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, std::nullopt), 10.0);
	const FVector3 Invalid{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, Invalid), 10.0);
	EXPECT_FALSE(std::isfinite(RendererPrivate::GetMeshSortDepth(View, Invalid, Transform, std::nullopt)));
}

TEST_F(FRendererSceneContractTests, StaticCommandMaskRanksOnlyPublishedPasses)
{
    using namespace Durin; using namespace RendererPrivate;
    using EPass = EMeshPipelinePass;
    FStaticMeshBatchRelevance Relevance;
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::GBuffer), INDEX_NONE);
    Relevance.CommandInfosBase = 5;
    Relevance.CommandInfosMask = MeshPassMask(EPass::GBuffer) | MeshPassMask(EPass::Forward);
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::Forward), 5);
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::GBuffer), 6);
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::ShadowDepth), INDEX_NONE);
    Relevance.CommandInfosMask |= MeshPassMask(EPass::ShadowDepth);
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::ShadowDepth), 6);
    EXPECT_EQ(Relevance.GetStaticMeshCommandInfoIndex(EPass::GBuffer), 7);
}



TEST_F(FRendererSceneContractTests, PublishedDynamicCommandsSurviveStorageGrowthAndViewMove)
{
    using namespace Durin; using namespace RendererPrivate;
    constexpr auto PassType = EMeshPipelinePass::Forward;
    FMeshDrawCommandPassSet View;
    auto& Pass = View.Get(PassType);
    FMeshDrawCommand Initializer;
    Initializer.DepthBias = {1.f, 2.f, 3.f};
    AddTestMeshDrawCommand(Pass, Initializer, {}, {.PrimitiveId = 42});
    ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
    const auto* Stored = Pass.GetMeshDrawCommands().front().Command;
    for (uint32 Index = 0; Index < 2048; ++Index)
        AddTestMeshDrawCommand(Pass, {}, {}, {});
    const auto Moved = std::move(View);
    ASSERT_EQ(&Moved.Get(PassType), &Pass);
    ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 2049u);
    ASSERT_EQ(Pass.GetMeshDrawCommands().front().Command, Stored);
    ASSERT_TRUE(Stored && Stored->bFinalized);
    EXPECT_EQ(Pass.GetMeshDrawCommands().front().PrimitiveId, 42u);
    const auto& Visible = Pass.GetMeshDrawCommands().front();
    EXPECT_EQ(Visible.DrawInfo.Offset, INDEX_NONE_U32);
    EXPECT_EQ(Stored->DepthBias, (std::array<float, 3>{1.f, 2.f, 3.f}));
}

TEST_F(FRendererSceneContractTests, TranslucentPassSortsBackToFrontAndBreaksDepthTiesByPrimitive)
{
	using namespace Durin;
	using namespace RendererPrivate;
	EnqueueRenderCommand("TranslucentCommandOrder", [](FRHICommandListImmediate&) {
		FGPUSceneDynamicContext Submission;
		FMeshDrawCommandPassSet Passes;
		ASSERT_TRUE(Passes.GPUSceneView.Bind(Submission, 0));
		auto& Pass = Passes.Get(EMeshPipelinePass::SortedTranslucency);
		for (uint32 Id : {3u, 2u, 1u})
		{
			FMeshDrawCommand Command;
			AddTestMeshDrawCommand(Pass, std::move(Command), {}, {
				.SceneData = {Id}, .BasePass = EMeshBasePass::Translucent,
				.SortDepth = Id == 3 ? 10.0 : 20.0, .PrimitiveId = Id});
		}
		FRDGBuilder Graph;
		ASSERT_TRUE(SetupMeshDrawCommands(Graph, Passes, Submission, false, 4));
		const auto Instances = Pass.GetMeshDrawCommands();
		ASSERT_EQ(Instances.size(), 3u);
		for (uint32 I = 0; I < 3; ++I) EXPECT_EQ(Instances[I].PrimitiveId, I + 1);
	});
	FlushRenderingCommands();
}
