#include "RHIBufferUploadData.h"
#include "RenderingThreadTest.h"
#include "MeshDrawCommandTestSupport.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialShaderMap.h"
#include "Tasks/TaskScheduler.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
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

namespace Durin
{
    struct FSceneUniformBufferTestAccess
    {
        static auto BindInstances(FSceneUniformBuffer& Uniforms, FRDGBuilder& Graph, const FGPUScene& Scene) -> void
        {
            const auto Instances = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("CullingSceneInstances",
                128 * sizeof(FInstanceSceneShaderData), 16, EBufferUsageFlags::StructuredBuffer));
            Uniforms.Set(Scene);
            Uniforms.Buffer = Graph.CreateUniformBuffer(FGPUSceneResourceParameters::Register(Graph, {FBufferRHIRef{}, Instances, FBufferRHIRef{}}, 1, 64, 1));
        }
    };

    struct FInstanceCullingContextTestAccess
    {
        static auto SetDispatched(FInstanceCullingContext& Context, bool Value) -> void { Context.GPU->Work.Result.bDispatched = Value; }
    };
}

using FRendererSceneContractTests = Durin::Testing::FRenderingThreadTest;

TEST_F(FRendererSceneContractTests, MeshPassProcessorsSelectPassShaders)
{
	using namespace Durin; using namespace RendererPrivate;
	std::unordered_set<uint8> Registered;
	for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
	{
		const auto* Processor = &FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
		EXPECT_TRUE(EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands));
		EXPECT_TRUE(Registered.insert(static_cast<uint8>(Processor->GetPass())).second);
		EXPECT_EQ(&FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Processor->GetPass()), Processor);
		EXPECT_NE(Processor->GetFragmentShader(EMaterialBlendMode::Opaque).Type, nullptr);
	}
	const auto& Shadow = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
	EXPECT_EQ(Shadow.GetVertexFactoryPass(), MaterialMeshPassShadow);
	EXPECT_NE(Shadow.GetFragmentShader(EMaterialBlendMode::Opaque).Type, Shadow.GetFragmentShader(EMaterialBlendMode::Masked).Type);
	EXPECT_NE(Shadow.GetFragmentShader(EMaterialBlendMode::Masked).Type,
		FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward).GetFragmentShader(EMaterialBlendMode::Masked).Type);
	EXPECT_EQ(FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer).GetVertexFactoryPass(), MaterialMeshPassGBuffer);
	FMaterialStaticProperties SkyMaterial;
	SkyMaterial.ShadingModel = EMaterialShadingModel::Unlit;
	SkyMaterial.bIsSky = true;
	for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
	{
		const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
		EXPECT_EQ(Processor.IsMeshRelevant(SkyMaterial),
			Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::HybridSky || Pass == EMeshPipelinePass::HitProxy);
	}
	const auto& Water = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::SingleLayerWater);
	EXPECT_FALSE(Water.IsMeshRelevant({}));
	FMaterialStaticProperties WaterMaterial;
	WaterMaterial.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	EXPECT_TRUE(Water.IsMeshRelevant(WaterMaterial));
	const auto Pipeline = Water.DescribeMeshDraw(MakeMeshPipelineState(WaterMaterial, {}),
		FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList, EMaterialBlendMode::Opaque);
	EXPECT_EQ(Pipeline.RenderTargets.NumColorRenderTargets, 3u);
	EXPECT_EQ(Pipeline.Depth.CompareOp, ERHIDepthCompareOp::Equal);
	EXPECT_FALSE(Pipeline.Depth.bEnableWrite);
	EXPECT_FALSE(EnumHasAnyFlags(Pipeline.ColorBlends[0].ColorWriteMask, ERHIColorWriteMask::Alpha));
}

TEST_F(FRendererSceneContractTests, MeshPassCollectorsCoverEffectiveDrawRasterStates)
{
	using namespace Durin; using namespace RendererPrivate;
	FSceneRenderPreparationConfig Config;
	for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
		for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
			for (uint8 Bits = 0; Bits < 8; ++Bits)
			{
				const auto* Processor = &FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
				FMaterialStaticProperties Material;
				Material.BlendMode = Blend;
				FPSOPrecacheParams Params;
				Params.bWireframe = (Bits & 2) != 0;
				Params.bOrientationChanging = (Bits & 4) != 0;
				const auto Draw = Processor->DescribeMeshDraw(MakeMeshPipelineState(Material,
					{Params.bWireframe, (Bits & 1) != 0, Params.bOrientationChanging}), Params.Topology, Blend);
				const auto Variants = Processor->GetPSOPrecacheVariants(Config, Params);
				EXPECT_TRUE(std::ranges::any_of(Variants, [&](const auto& Variant) {
					const auto Collected = Processor->DescribeMeshDraw(MakeMeshPipelineState(Material, Variant.Raster),
						Params.Topology, Blend);
					return Draw.RenderTargets == Collected.RenderTargets && Draw.Rasterizer == Collected.Rasterizer
						&& Draw.Depth == Collected.Depth && Draw.ColorBlends == Collected.ColorBlends;
				}));
			}
}

TEST_F(FRendererSceneContractTests, PassProcessorRegistrationRejectsInvalidFactoriesWithoutReplacingLivePasses)
{
	using namespace Durin; using namespace RendererPrivate;
	const auto Pass = EMeshPipelinePass::Forward;
	const auto* Original = &FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
	const auto UnexpectedCreate = +[](int32) -> std::unique_ptr<FMeshPassProcessor> {
		ADD_FAILURE() << "A duplicate factory must not be invoked.";
		return {};
	};
	{
		FRegisterPassProcessorCreateFunction Duplicate(UnexpectedCreate, EShadingPath::Deferred, Pass, EMeshPassFlags::None);
		EXPECT_FALSE(Duplicate.IsRegistered());
		EXPECT_EQ(&FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass), Original);
	}
	EXPECT_TRUE(FPassProcessorManager::IsRegistered(EShadingPath::Deferred, Pass));
	EXPECT_EQ(&FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass), Original);
	const auto First = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass);
	const auto Second = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass);
	ASSERT_TRUE(First && Second);
	EXPECT_NE(First.get(), Second.get());
	EXPECT_EQ(First->GetPass(), Pass);
	EXPECT_EQ(Second->GetPass(), Pass);

	FRegisterPassProcessorCreateFunction Null(nullptr, EShadingPath::Deferred, EMeshPipelinePass::Forward, EMeshPassFlags::None);
	EXPECT_FALSE(Null.IsRegistered());
	const auto Invalid = static_cast<EMeshPipelinePass>(255);
	const auto Create = +[](int32) -> std::unique_ptr<FMeshPassProcessor> { return {}; };
	FRegisterPassProcessorCreateFunction Registration(Create, EShadingPath::Deferred, Invalid, EMeshPassFlags::None);
	EXPECT_FALSE(Registration.IsRegistered());
	EXPECT_FALSE(FPassProcessorManager::IsRegistered(EShadingPath::Deferred, Invalid));
	EXPECT_FALSE(FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Invalid));
}

TEST_F(FRendererSceneContractTests, MeshPassRegistrationsAreScopedToShadingPath)
{
	using namespace Durin; using namespace RendererPrivate;
	constexpr auto Pass = EMeshPipelinePass::HitProxy;
	const auto DesktopIndex = FPassProcessorManager::GetPSOCollectorIndex(EShadingPath::Deferred, Pass);
	ASSERT_GE(DesktopIndex, 0);
	const auto Create = +[](int32 Index) {
		EXPECT_EQ(Index, 17);
		return FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass);
	};
	{
		FRegisterPassProcessorCreateFunction Mobile(Create, EShadingPath::Mobile, Pass, EMeshPassFlags::None, 17);
		ASSERT_TRUE(Mobile.IsRegistered());
		EXPECT_EQ(FPassProcessorManager::GetPassFlags(EShadingPath::Mobile, Pass), EMeshPassFlags::None);
		EXPECT_EQ(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands);
		EXPECT_EQ(FPassProcessorManager::GetPSOCollectorIndex(EShadingPath::Mobile, Pass), 17);
		EXPECT_TRUE(FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Mobile, Pass));
		EXPECT_NE(&FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Mobile, Pass),
			&FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass));
	}
	EXPECT_FALSE(FPassProcessorManager::IsRegistered(EShadingPath::Mobile, Pass));
	EXPECT_EQ(FPassProcessorManager::GetPassFlags(EShadingPath::Mobile, Pass), EMeshPassFlags::None);
	EXPECT_EQ(FPassProcessorManager::GetPSOCollectorIndex(EShadingPath::Mobile, Pass), -1);
	EXPECT_EQ(FPassProcessorManager::GetPSOCollectorIndex(EShadingPath::Deferred, Pass), DesktopIndex);
}

TEST_F(FRendererSceneContractTests, AddMeshBatchFiltersBeforeBuildingShadersOrCommands)
{
    using namespace Durin; using namespace RendererPrivate;
    EnqueueRenderCommand("AddMeshBatchFiltering", [](FRHICommandListImmediate& Commands) {
        const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
        ASSERT_TRUE(Factory);
        for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
        for (const auto Shading : {EMaterialShadingModel::DefaultLit, EMaterialShadingModel::Unlit, EMaterialShadingModel::SingleLayerWater})
        for (bool Main : {false, true})
        for (bool Shadow : {false, true})
        for (bool GBuffer : {false, true})
        for (bool DisableDepthWrites : {false, true})
        for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred)) {
            FMaterialStaticProperties Material;
            Material.BlendMode = Blend; Material.ShadingModel = Shading;
            const bool Translucent = Blend == EMaterialBlendMode::Translucent;
            const bool Water = Shading == EMaterialShadingModel::SingleLayerWater;
            if (DisableDepthWrites) Material.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
            const bool Deferred = GBuffer && !Translucent && !Water;
            bool Relevant = Main;
            if (Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::HybridSky) Relevant = false;
            else if (Pass == EMeshPipelinePass::ShadowDepth) Relevant = Shadow && !Translucent;
            else if (Pass == EMeshPipelinePass::GBuffer) Relevant = Main && Deferred;
            else if (Pass == EMeshPipelinePass::SortedTranslucency) Relevant = Main && Translucent;
            else if (Pass == EMeshPipelinePass::SingleLayerWater || Pass == EMeshPipelinePass::SingleLayerWaterDepth) Relevant = Main && !Translucent && Water;
            const FMeshPassProcessorBatch Batch{Material, *Factory, {}, EGeometryTopology::TriangleList, {Shadow, Main}, GBuffer};
            FMeshPassShaders Empty;
            FGraphicsPipelineStateInitializer Initializer;
            auto ProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass); auto& Processor = *ProcessorInstance;
            ASSERT_EQ(Processor.ShouldDrawBatch(Batch), Relevant);
            if (Relevant) {
                const auto Preparation = Processor.BuildPSOInitializer(Batch, Empty, nullptr, Initializer);
                EXPECT_EQ(Preparation.Status, EShaderBuildStatus::Error);
                EXPECT_EQ(Preparation.Error, "Mesh pipeline preparation does not match the selected pass shaders.");
            }
            FMeshMaterialUniforms Uniform;
            const FMeshDrawCommandBuildInput Input{nullptr, {}, nullptr, {}, Uniform};
            FParallelMeshDrawCommandPass Published(Pass);
            FDynamicPassMeshDrawListContext Context(Published);
            Processor.SetDrawListContext(&Context);
            const auto Result = Processor.BuildMeshDrawCommands(Batch, Input);
            EXPECT_EQ(Result.Status, Relevant ? EShaderBuildStatus::Error : EShaderBuildStatus::Ok);
            EXPECT_EQ(Result.Error.empty(), !Relevant);
            EXPECT_EQ(Initializer.BoundShaders.VertexShader, nullptr); EXPECT_TRUE(Published.GetMeshDrawCommands().empty());
        }
    });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneContractTests, CachedAndDynamicMeshContextsRejectUnpreparedPassesWithoutPublishing)
{
    using namespace Durin; using namespace RendererPrivate;
    EnqueueRenderCommand("PerPassMeshCommandContexts", [](FRHICommandListImmediate& Commands) {
        auto Binding = std::make_shared<FStaticMeshBatchBinding>();
        const auto Factory = FindMeshVertexFactory(Binding->GetFactoryKey()); ASSERT_TRUE(Factory);
        FMeshBatch Mesh;
        FMeshPassShaderBindings Pipeline;
        FMeshMaterialUniforms Material;
        FMeshDrawCommandBuildInput Input{Binding.get(), Mesh, nullptr, Pipeline, Material};
        const FMeshPassProcessorBatch Batch{FMaterialStaticProperties{}, *Factory,
            {}, EGeometryTopology::TriangleList, {}};
        auto ProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward); auto& Processor = *ProcessorInstance;
        FCachedPassMeshDrawListContextDeferred Cached;
        Processor.SetDrawListContext(&Cached);
        const auto CachedResult = Processor.BuildMeshDrawCommands(Batch, Input);
        EXPECT_EQ(CachedResult.Status, EShaderBuildStatus::Error);
        FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::Forward);
        FDynamicPassMeshDrawListContext Dynamic(Pass);
        Processor.SetDrawListContext(&Dynamic);
        // Reuse one destination across failed batches; neither failure publishes a command.
        for (uint32 Index = 0; Index < 2; ++Index) {
            EXPECT_EQ(Processor.BuildMeshDrawCommands(Batch, Input).Status, EShaderBuildStatus::Error);
            EXPECT_TRUE(Pass.GetMeshDrawCommands().empty());
        }
        Processor.SetDrawListContext(nullptr);
        EXPECT_NE(Processor.BuildMeshDrawCommands(Batch, Input).Error.find("local draw-list context"), std::string::npos);
        const auto& Prototype = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
        EXPECT_NE(Prototype.BuildMeshDrawCommands(Batch, Input).Error.find("local draw-list context"), std::string::npos);
    });
    FlushRenderingCommands();
}

namespace
{
    auto MakeTestMeshDrawCommands(std::span<const Durin::RendererPrivate::FMeshDrawInstance> Prepared, const Durin::FMeshDrawCommandPassSet& Source)
        -> Durin::FMeshDrawCommandPassSet
    {
        using namespace Durin; using namespace RendererPrivate;
        FMeshDrawCommandPassSet Result;
        Result.GPUSceneView = Source.GPUSceneView;
        const auto& OriginalPass = Source.Get(EMeshPipelinePass::GBuffer);
        const auto Original = OriginalPass.GetMeshDrawCommands();
        auto& Pass = Result.Get(EMeshPipelinePass::GBuffer);
        for (uint32 Index = 0; Index < Prepared.size(); ++Index)
        {
            const auto& Item = Original[Index % Original.size()];
            Pass.AddCachedMeshDrawCommand(*Item.Command, {}, Pass.AddInstance(Prepared[Index]), Item.StateBucketId);
        }
        return Result;
    }
    auto PrepareTestMeshDrawCommands(Durin::FRDGBuilder& Graph, std::span<const Durin::RendererPrivate::FMeshDrawInstance> Prepared, const Durin::FMeshDrawCommandPassSet& Source)
        -> Durin::FMeshDrawCommandPassSet
    {
        auto Result = MakeTestMeshDrawCommands(Prepared, Source);
        require(Durin::RendererPrivate::SetupMeshDrawCommands(Graph, Result, *Source.GPUSceneView.Context, false, 64));
        return Result;
    }
    auto BuildTestInstanceCullingPlan(Durin::FInstanceCullingManager& Manager, std::span<const Durin::RendererPrivate::FMeshDrawInstance> Prepared, const Durin::FMeshDrawCommandPassSet& Resolved,
        const Durin::FSceneView& View,
        size_t Budget = Durin::FInstanceCullingContext::MaximumGeneratedBytes,
        Durin::FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr) -> std::unique_ptr<Durin::FInstanceCullingContext>
    {
        auto Context = Manager.CreateContext(Manager.RegisterView(View), Durin::RendererPrivate::EMeshPipelinePass::GBuffer);
        Durin::FRDGBuilder Graph;
        const auto Ready = PrepareTestMeshDrawCommands(Graph, Prepared, Resolved);
        const auto Span = Ready.Get(Durin::RendererPrivate::EMeshPipelinePass::GBuffer).GetMeshDrawCommands();
        Durin::RendererPrivate::FMeshCommandOneFrameArray Commands(Span.begin(), Span.end());
        return Context->SetupDrawCommands(Commands, Ready.Get(Durin::RendererPrivate::EMeshPipelinePass::GBuffer).GetInstances(),
            Ready.GPUSceneView.Context, Diagnostics, true, Budget) ? std::move(Context) : nullptr;
    }
}

TEST(InstanceCullingLoadBalancer, SplitsRangesAndRestoresPartialBatches)
{
    using namespace Durin;
    FInstanceCullingLoadBalancer Balancer;
    Balancer.Add(10, 5, 0);
    const auto Before = Balancer.Checkpoint();
    Balancer.Add(15, 130, 0);
    ASSERT_EQ(Balancer.GetBatches().size(), 3u);
    ASSERT_EQ(Balancer.GetItems().size(), 3u);
    EXPECT_EQ(Balancer.GetItems()[0].GetNumInstances(), 64u);
    EXPECT_EQ(Balancer.GetItems()[2].GetInstanceDataOffset(), 138u);
    EXPECT_EQ(Balancer.GetItems()[2].GetNumInstances(), 7u);
    Balancer.Restore(Before);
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
    const auto OriginalItems = Balancer.GetItems();
    const auto Items = Balancer.TakeItems();
    EXPECT_EQ(Items.data(), OriginalItems.data());
    EXPECT_EQ(Items.size(), OriginalItems.size());
    EXPECT_EQ(Balancer.GetNumItems(), Items.size());
    EXPECT_EQ(Balancer.GetTotalNumInstances(), Candidate);
}

TEST_F(FRendererSceneContractTests, UnCulledFillRestartsPrefixesAndRetainsOnlySceneIds)
{
    using namespace Durin;
    using FBalancer = FInstanceCullingLoadBalancer;
    FUnCulledInstanceLoadBalancer Singles;
    for (uint32 I = 0; I < 65; ++I) Singles.AddSingle(200 - 2 * I);
    std::vector<std::vector<uint32>> Views;
    Views.push_back(Singles.TakeIds());
    ASSERT_EQ(Singles.GetNumBatches(), 2u);
    EXPECT_EQ(Singles.GetBatch(0).GetNumItems(), 64u);
    EXPECT_EQ(Singles.GetBatch(1).GetFirstItem(), 64u);
    EXPECT_EQ(Singles.GetBatch(1).GetNumItems(), 1u);
    Singles.Reset();
    for (uint32 I = 0; I < 7; ++I) Singles.AddSingle(FBalancer::OffsetLimit - 1 - I);
    Views.push_back(Singles.TakeIds());
    const auto Capacity = (Views[0].capacity() + Views[1].capacity()) * sizeof(uint32);
    auto Upload = FRHIBufferUploadData::TakeSegments<uint32, FBalancer::FPackedItem, FUnCulledInstanceLoadBalancer::FillItems>(std::move(Views));
    EXPECT_EQ(Upload->GetOwnedPayloadBytes(), Capacity);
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

TEST_F(FRendererSceneContractTests, MeshCommandMetadataSeparatesGeometryEligibilityFromSceneAddressing)
{
	using namespace Durin;
	using namespace RendererPrivate;
	FMeshBatch Mesh;
	FGeometryDrawRange Draw{.bIndexed = true, .ElementCount = 3};
	FVertexDeclarationElementList Elements{};
	const auto Build = [&](EMaterialBlendMode Blend = EMaterialBlendMode::Opaque, bool Spline = false) {
		return FMeshDrawCommandMetadata::Build(Draw, Elements, Blend, GetMeshInstanceSource(Mesh), Spline, true);
	};
	const auto Plain = Build();
	EXPECT_EQ(Plain.BasePass, EMeshBasePass::Opaque);
	EXPECT_TRUE(Plain.bSupportsGBuffer);
	EXPECT_TRUE(Plain.bSupportsDynamicInstancing);
	EXPECT_EQ(Plain.Culling, EMeshInstanceCulling::None);

	Mesh.InstanceSceneDataId = {7};
	const auto Masked = Build(EMaterialBlendMode::Masked);
	EXPECT_EQ(Masked.BasePass, EMeshBasePass::Masked);
	EXPECT_TRUE(Masked.bSupportsDynamicInstancing);
	EXPECT_EQ(Masked.Culling, EMeshInstanceCulling::Optional);
	const auto Translucent = Build(EMaterialBlendMode::Translucent);
	EXPECT_EQ(Translucent.BasePass, EMeshBasePass::Translucent);
	EXPECT_FALSE(Translucent.bSupportsDynamicInstancing);
	EXPECT_FALSE(Translucent.SupportsInstanceCulling());
	const auto Spline = Build(EMaterialBlendMode::Opaque, true);
	EXPECT_TRUE(Spline.bSpline);
	EXPECT_FALSE(Spline.bSupportsDynamicInstancing);
	EXPECT_FALSE(Spline.SupportsInstanceCulling());

	Draw.bIndexed = false;
	EXPECT_TRUE(Build().bSupportsDynamicInstancing);
	EXPECT_FALSE(Build().SupportsInstanceCulling());
	Draw.bIndexed = true;
	Draw.InstanceCount = 2;
	EXPECT_EQ(Build().InstanceCount, 2u);
	EXPECT_FALSE(Build().bSupportsDynamicInstancing);
	EXPECT_FALSE(Build().SupportsInstanceCulling());
	Draw.InstanceCount = 1;
	Elements[0] = FVertexElement(1, 0, EVertexElementType::Float4, 0, 16, FRHIVertexElementIdentity::EInputRate::Instance);
	EXPECT_FALSE(Build().bSupportsDynamicInstancing);
	EXPECT_FALSE(Build().SupportsInstanceCulling());

	Elements = {};
	Mesh.InstanceSceneDataId = {};
	Mesh.bFetchInstanceCountFromScene = true;
	EXPECT_FALSE(Build().bSupportsDynamicInstancing);
	EXPECT_EQ(Build().Culling, EMeshInstanceCulling::Required);
	Draw.bIndexed = false;
	EXPECT_FALSE(Build().bSupportsDynamicInstancing);
	EXPECT_FALSE(Build().SupportsInstanceCulling());
}

TEST_F(FRendererSceneContractTests, TranslucentCommandSortUsesSectionCenterOrWorldBounds)
{
	using namespace Durin;
	FSceneView View;
	View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::ViewDepth;
	View.ViewMatrix = FMatrix(1.0);
	RendererPrivate::FMeshDrawInstance Instance;
	const auto Transform = Math::TranslationMatrix(FVector3{5.0, 0.0, 0.0});
	const FVector3 Center{10.0, 0.0, 0.0};
	ASSERT_TRUE(Instance.SetTranslucentSortDepth(View, Center, Transform, FVector3{2.0, 0.0, 0.0}));
	EXPECT_DOUBLE_EQ(Instance.SortDepth, 7.0);
	ASSERT_TRUE(Instance.SetTranslucentSortDepth(View, Center, Transform, std::nullopt));
	EXPECT_DOUBLE_EQ(Instance.SortDepth, 10.0);
	const FVector3 Invalid{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
	ASSERT_TRUE(Instance.SetTranslucentSortDepth(View, Center, Transform, Invalid));
	EXPECT_DOUBLE_EQ(Instance.SortDepth, 10.0);
	EXPECT_FALSE(Instance.SetTranslucentSortDepth(View, Invalid, Transform, std::nullopt));
}

TEST_F(FRendererSceneContractTests, GBufferGPUCullingPlanPreservesIndexedArguments)
{
	using namespace Durin;
	using RendererPrivate::EMeshInstanceCulling;
	std::vector<RendererPrivate::FMeshDrawInstance> Prepared{{.SceneData = {0},
		.Metadata = {.bSupportsGBuffer = true, .bSupportsDynamicInstancing = true}}};
	const FGeometryDrawRange Geometry{.bIndexed = true, .ElementCount = 36, .FirstElement = 7, .VertexOffset = -2};
	FMeshDrawCommandPassSet Resolved;

	auto GPUCommand = std::make_shared<RendererPrivate::FMeshDrawCommand>();
	const auto FragmentShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
	GPUCommand->FragmentBindings.Shader = FragmentShader.GetReference();
	RendererPrivate::FGraphicsMinimalPipelineStateInitializer PipelineInitializer;
    PipelineInitializer.VertexDeclaration = new FTestMeshDeclaration;
    constexpr auto PassType = RendererPrivate::EMeshPipelinePass::GBuffer;
    const auto IndexBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("CullingIndices", 256, 4, EBufferUsageFlags::IndexBuffer));
    GPUCommand->IndexBuffer = IndexBuffer; GPUCommand->DrawParameters = Geometry.GetIndexedDrawArguments();
	const auto Pipeline = RendererPrivate::AcquirePersistentPipelineState(PipelineInitializer);
	GPUCommand->bCached = GPUCommand->bFinalized = true;
	GPUCommand->CachedPipelineId = Pipeline.GetId();
	Resolved.Get(PassType).AddCachedMeshDrawCommand(*GPUCommand, {}, 0, 0);

    FGPUSceneDynamicContext SceneData;
    Resolved.GPUSceneView.Context = &SceneData;
    Resolved.GPUSceneView.PersistentRevision = SceneData.GetGPUScene().GetPersistentRevision();
	FSceneUniformBuffer SceneUniforms;
	FInstanceCullingResources CullingResources;
	FRDGBuilder CullingGraph;
	FSceneUniformBufferTestAccess::BindInstances(SceneUniforms, CullingGraph, SceneData.GetGPUScene());
	FInstanceCullingManager Manager(CullingGraph, SceneUniforms, CullingResources);
	FSceneView View;
	EXPECT_TRUE(BuildTestInstanceCullingPlan(
		Manager, Prepared, Resolved, View));
	for (uint32 Index = 1; Index < 64; ++Index)
	{
		Prepared.push_back(Prepared.front());
		Prepared.back().SceneData = {Index};
	}
    for (const bool bMerge : {false, true})
    {
        auto Ready = MakeTestMeshDrawCommands(Prepared, Resolved);
        auto& Pass = Ready.Get(PassType);
        FInstanceCullingManager Phase(CullingGraph, SceneUniforms, CullingResources);
        ASSERT_TRUE(RendererPrivate::SetupMeshDrawCommands(CullingGraph, Ready, SceneData, bMerge, 64,
            Phase.CreateContext(Phase.RegisterView(View), PassType)));
        FInstanceCullingDrawParams DrawParams;
        auto& Stats = *CullingGraph.AllocObject<FInstanceCullingTelemetry>();
        ASSERT_TRUE(Phase.RegisterPass(Pass, Stats, false));
        ASSERT_TRUE(Phase.SealPhase(PassType));
        ASSERT_TRUE(Pass.BuildRenderingCommands(CullingGraph, DrawParams));
        EXPECT_TRUE(DrawParams.InstanceIds[DrawParams.Visible].operator->());
        EXPECT_FALSE(DrawParams.InstanceIds[DrawParams.Direct].operator->());
        const auto& Context = Pass.GetInstanceCullingContext();
        EXPECT_EQ(Context.GetCandidateCount(), 0u);
        ASSERT_EQ(Pass.GetMeshDrawCommands().size(), bMerge ? 1u : 64u);
        EXPECT_EQ(Pass.GetInstances().size(), 64u);
        EXPECT_EQ(Pass.GetMeshDrawCommands().front().NumSourceDraws, bMerge ? 64u : 1u);
        EXPECT_EQ(Pass.GetBasePassRange(EMeshBasePass::Opaque).NumCommands, bMerge ? 1u : 64u);
        EXPECT_TRUE(Context.GetGenericLoadBalancer().GetItems().empty());
        const auto& Singles = Context.GetUnCulledLoadBalancer();
        ASSERT_EQ(Singles.GetTotalNumInstances(), 64u);
        ASSERT_EQ(Singles.GetNumBatches(), 1u);
        EXPECT_EQ(Singles.GetBatch(0).GetNumItems(), 64u);
        EXPECT_TRUE(Context.GetArguments().empty());
        if (bMerge)
        {
            const auto& Leader = Pass.GetMeshDrawCommands().front();
            EXPECT_EQ(Leader.InstanceIdStream, FInstanceCullingDrawParams::Visible);
            EXPECT_EQ(Leader.PrimitiveIdBufferOffset, 0u);
            EXPECT_EQ(Leader.NumInstances, 64u);
        }
        EXPECT_EQ(Context.GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
    }

	// Expanded ISM draws still require per-instance visibility.
	for (auto& Instance : Prepared) Instance.Metadata.Culling = EMeshInstanceCulling::Optional;
	const auto Plan = BuildTestInstanceCullingPlan(
		Manager, Prepared, Resolved, View);
	ASSERT_TRUE(Plan);
	ASSERT_EQ(Plan->GetCandidateCount(), 64u);
	ASSERT_EQ(Plan->GetArguments().size(), 1u);
	EXPECT_EQ(Plan->GetArguments()[0].IndexCount, 36u);
	EXPECT_EQ(Plan->GetArguments()[0].InstanceCount, 0u);
	EXPECT_EQ(Plan->GetArguments()[0].FirstIndex, 7u);
	EXPECT_EQ(Plan->GetArguments()[0].VertexOffset, -2);
	EXPECT_EQ(Plan->GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
    ASSERT_EQ(Plan->GetGenericLoadBalancer().GetItems().size(), 1u);
    EXPECT_EQ(Plan->GetGenericLoadBalancer().GetItems().front().GetInstanceDataOffset(), 0u);
    EXPECT_EQ(Plan->GetGenericLoadBalancer().GetItems().front().GetPayload(), 0u);
    EXPECT_EQ(Plan->GetGenericLoadBalancer().GetItems().front().GetBatchPrefix(), 0u);
    // Only adjacent draws with the same valid bucket can share a culling argument.
    {
        FRDGBuilder SetupGraph;
        auto Ready = PrepareTestMeshDrawCommands(SetupGraph, Prepared, Resolved);
        const auto Span = Ready.Get(PassType).GetMeshDrawCommands();
        RendererPrivate::FMeshCommandOneFrameArray Visible(Span.begin(), Span.end());
        auto Sources = std::ranges::to<std::vector>(Ready.Get(PassType).GetInstances());
        auto Context = Manager.CreateContext(Manager.RegisterView(View), PassType);
        {
            auto Unculled = Manager.CreateContext(Manager.RegisterView(View), PassType, false, true);
            auto Draws = Visible;
            ASSERT_TRUE(Unculled->SetupDrawCommands(Draws, Sources, &SceneData));
            ASSERT_EQ(Draws.size(), 1u);
            EXPECT_EQ(Draws.front().InstanceIdStream, FInstanceCullingDrawParams::Visible);
            EXPECT_FALSE(Unculled->HasIndirectArgs(0));
            EXPECT_FALSE(Unculled->ObservesVisibility());
            EXPECT_EQ(Sources.front().Metadata.Culling, EMeshInstanceCulling::Optional);
            const auto Failed = Unculled->SubmitDrawCommands(Draws, Ready.Get(PassType).GetPipelineStateSet(),
                {}, 0, 1, FRHICommandListImmediate::Get());
            EXPECT_FALSE(Failed.bComplete);
            EXPECT_EQ(Failed.Rejected, 64u);
            EXPECT_EQ(Failed.NativeSubmissions, 0u);
        }
        {
            // Adjacent commands in the same state bucket may need different kernels.
            auto Mixed = Sources;
            Mixed[1].Metadata.Culling = EMeshInstanceCulling::None;
            auto Draws = Visible;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Mixed, &SceneData));
            ASSERT_EQ(Draws.size(), 3u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetTotalNumInstances(), 63u);
            EXPECT_EQ(Context->GetUnCulledLoadBalancer().GetTotalNumInstances(), 1u);
            EXPECT_EQ(Context->GetCandidateCount(), 63u);
            EXPECT_EQ(Draws[1].PrimitiveIdBufferOffset, 63u);
            ASSERT_EQ(Context->GetArguments().size(), 2u);
            EXPECT_EQ(Context->GetArguments()[1].FirstInstance, 1u);
            const auto Budget = Context->GetCullingBufferBytes();
            EXPECT_EQ(Budget, 64u * sizeof(uint32) + 3u * sizeof(FInstanceCullingLoadBalancer::FPackedItem)
                + 2u * 8u + 2u * sizeof(FRHIDrawIndexedIndirectArguments));
            Draws = Visible;
            FInstanceCullingAdmissionDiagnostics Diagnostics;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Mixed, &SceneData, &Diagnostics, true, Budget - 1));
            EXPECT_EQ(Diagnostics.OverflowCandidates, 1u);
            EXPECT_EQ(Context->GetUnCulledLoadBalancer().GetTotalNumInstances(), 0u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetTotalNumInstances(), 63u);
        }
        for (const int32 Bucket : {1, INDEX_NONE})
        {
            auto Split = Visible;
            Split[2].StateBucketId = Bucket;
            ASSERT_TRUE(Context->SetupDrawCommands(Split, Sources, &SceneData));
            ASSERT_EQ(Split.size(), 3u);
            EXPECT_EQ(Split[0].NumSourceDraws, 2u);
            EXPECT_EQ(Split[1].FirstInstanceInput, 2u);
            EXPECT_EQ(Split[1].NumSourceDraws, 1u);
            EXPECT_EQ(Split[2].FirstInstanceInput, 3u);
            EXPECT_EQ(Split[2].NumSourceDraws, 61u);
            EXPECT_EQ(Context->GetArguments().size(), 3u);
            EXPECT_EQ(Context->GetCandidateCount(), 64u);
        }
        auto Unmerged = Visible;
        ASSERT_TRUE(Context->SetupDrawCommands(Unmerged, Sources, &SceneData, nullptr, false));
        EXPECT_EQ(Unmerged.size(), 64u);
        EXPECT_EQ(Context->GetArguments().size(), 64u);
        auto Direct = Visible;
        for (auto& Item : Direct) Item.StateBucketId = INDEX_NONE;
        ASSERT_TRUE(Context->SetupDrawCommands(Direct, Sources, &SceneData));
        EXPECT_EQ(Direct.size(), 64u);
        EXPECT_EQ(Context->GetArguments().size(), 64u);
        EXPECT_EQ(Context->GetCandidateCount(), 64u);
        const auto OriginalVisible = Visible;
        {
            // Two pages share a physical boundary. Coalesce it only inside an argument.
            const auto MakeSelection = [] {
                auto Owner = FMeshInstanceGroups::Create<2>(2, {4u, 0u}, [](uint32 Page) {
                    return FMeshInstanceRunPage({2u, 0u}, [Page](uint32, auto Slice) {
                        const uint32 First = Page ? 3u : 0u;
                        Slice[0] = {First, First};
                        Slice[1] = {First + 2, First + 2};
                    });
                });
                return std::shared_ptr<const FMeshInstanceRuns>(Owner, &(*Owner)[0]);
            };
            auto Sparse = Sources;
            Sparse.resize(2);
            Sparse[0].SceneData = {1, 6, MakeSelection()};
            Sparse[1].SceneData = {7, 6, Sparse[0].SceneData.Runs};
            EXPECT_EQ(Sparse[0].SceneData.Runs->NumRuns, 4u);
            auto Pair = OriginalVisible;
            Pair.resize(2);
            Pair[1].DepthBias[0] = 1.f;
            auto Shadow = Manager.CreateContext(Manager.RegisterView(View), RendererPrivate::EMeshPipelinePass::ShadowDepth, false);
            auto Draws = Pair;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Sparse, &SceneData));
            ASSERT_EQ(Context->GetGenericLoadBalancer().GetItems().size(), 6u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[2].GetInstanceDataOffset(), 6u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[3].GetPayload(), 1u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[3].GetBatchPrefix(), 4u);
            Draws = Pair;
            ASSERT_TRUE(Shadow->SetupDrawCommands(Draws, Sparse, &SceneData));
            ASSERT_EQ(Shadow->GetGenericLoadBalancer().GetItems().size(), 6u);
            EXPECT_NE(Shadow->GetGenericLoadBalancer().GetItems().data(), Context->GetGenericLoadBalancer().GetItems().data());
            EXPECT_NE(Shadow->GetArguments().data(), Context->GetArguments().data());
            EXPECT_EQ(Shadow->GetArguments().front().InstanceCount, 4u);
            EXPECT_EQ(Context->GetArguments().front().InstanceCount, 0u);
            Draws = Pair;
            Draws[1].DepthBias = Draws[0].DepthBias;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Sparse, &SceneData));
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems().size(), 5u);
            EXPECT_EQ(Context->GetArguments().size(), 1u);
            Draws = Pair;
            FInstanceCullingAdmissionDiagnostics Diagnostics;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Sparse, &SceneData, &Diagnostics, true, 80));
            EXPECT_EQ(Diagnostics.OverflowCandidates, 4u);
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems().size(), 3u);
            Draws = Pair;
            for (auto& Source : Sparse)
            {
                Source.Metadata.bSupportsDynamicInstancing = false;
                Source.Metadata.Culling = EMeshInstanceCulling::Required;
            }
            Draws[1].DepthBias = Draws[0].DepthBias;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Sparse, &SceneData));
            EXPECT_EQ(Context->GetArguments().size(), 2u);
            EXPECT_EQ(Draws.size(), 2u);
            Draws = Pair;
            Sparse[0].SceneData.InstanceId = 2;
            ASSERT_TRUE(Context->SetupDrawCommands(Draws, Sparse, &SceneData));
            EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems().front().GetInstanceDataOffset(), 2u);
            EXPECT_EQ(Shadow->GetGenericLoadBalancer().GetItems().front().GetInstanceDataOffset(), 1u);
        }
        EXPECT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        ASSERT_EQ(Visible.size(), 1u); EXPECT_EQ(Visible[0].NumSourceDraws, 64u);
        Visible = OriginalVisible;
        EXPECT_EQ(Context->GetArguments().size(), 1u); EXPECT_EQ(Context->GetCandidateCount(), 64u);
        Visible[32].DepthBias[0] = 1.f;
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        ASSERT_EQ(Visible.size(), 3u);
        EXPECT_EQ(Visible[1].NumSourceDraws, 1u);
        Visible = OriginalVisible;
        auto Invalid = *Visible[32].Command;
        Invalid.FragmentBindings.Shader = nullptr;
        Visible[32].Command = &Invalid;
        Visible[32].StateBucketId = INDEX_NONE;
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        EXPECT_EQ(Context->GetCandidateCount(), 63u);
        Visible = OriginalVisible;
        Visible.push_back(Visible.back()); ++Visible.back().FirstInstanceInput;
        Sources.push_back(Sources.back()); Sources.back().Metadata.Culling = EMeshInstanceCulling::None;
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        ASSERT_EQ(Visible.size(), 2u);
        EXPECT_TRUE(Context->HasIndirectArgs(0));
        EXPECT_FALSE(Context->HasIndirectArgs(1));
        Visible = OriginalVisible; Sources.pop_back();
        EXPECT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, true);
        EXPECT_TRUE(Context->IsCullingDispatched());
        EXPECT_EQ(Context->GetArgumentIndex(0), 0u);
        EXPECT_EQ(Context->GetArgumentIndex(1), FInstanceCullingContext::InvalidArgument);
        EXPECT_EQ(Visible.size(), 1u);
        const auto InvalidSubset = Context->SubmitDrawCommands(Visible, Ready.Get(PassType).GetPipelineStateSet(), {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(InvalidSubset.bComplete); EXPECT_EQ(InvalidSubset.NativeSubmissions, 0u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, false);
        EXPECT_FALSE(Context->IsCullingDispatched());
        EXPECT_EQ(Context->GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
        // A second GPU group is command 1 in the final array, not a skipped member of group 0.
        Visible = OriginalVisible;
        for (auto Item : OriginalVisible) { Sources.push_back(Sources[Item.FirstInstanceInput]); Item.FirstInstanceInput += 64; Item.DepthBias[0] = 1.f; Visible.push_back(Item); }
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData)); ASSERT_EQ(Visible.size(), 2u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, true);
        const auto Subset = Context->SubmitDrawCommands(Visible, Ready.Get(PassType).GetPipelineStateSet(), {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(Subset.bComplete); EXPECT_EQ(Subset.Attempted, 64u); EXPECT_EQ(Subset.Rejected, 64u);
        EXPECT_EQ(Subset.Successful, 0u); EXPECT_EQ(Subset.NativeSubmissions, 0u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, false);
        // A planned indirect group cannot draw its leader as a direct instance range.
        const auto Undispatched = Context->SubmitDrawCommands(Visible, Ready.Get(PassType).GetPipelineStateSet(), {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(Undispatched.bComplete);
        EXPECT_EQ(Undispatched.Rejected, 64u);
        EXPECT_EQ(Undispatched.NativeSubmissions, 0u);
    }
	const size_t ExactBudget = Plan->GetCullingBufferBytes();
	EXPECT_EQ(ExactBudget, 64u * sizeof(uint32) + sizeof(FInstanceCullingLoadBalancer::FPackedItem) + 8u + sizeof(FRHIDrawIndexedIndirectArguments));

	FInstanceCullingAdmissionDiagnostics Admission;
	EXPECT_TRUE(BuildTestInstanceCullingPlan(Manager, Prepared, Resolved, View, ExactBudget, &Admission));
	EXPECT_EQ(Admission.OverflowCandidates, 0u);
	EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Prepared, Resolved, View, ExactBudget - 1, &Admission));
	EXPECT_EQ(Admission.OverflowCandidates, 64u);
	EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Prepared, Resolved, View, 0, &Admission));
	EXPECT_EQ(Admission.OverflowCandidates, 64u);
	{
		auto ManyPrepared = Prepared;
		auto ManyResolved = MakeTestMeshDrawCommands(Prepared, Resolved);
		std::deque<RendererPrivate::FMeshDrawCommand> GroupDraws;
		const size_t MaximumGroups = std::min(FInstanceCullingContext::MaximumGeneratedBytes / ExactBudget, FInstanceCullingContext::MaximumCandidates / 64);
		for (size_t Group = 1; Group <= MaximumGroups; ++Group)
		{
			auto& GroupDraw = GroupDraws.emplace_back(*GPUCommand);
            std::get<FRHIDrawIndexedArguments>(GroupDraw.DrawParameters).FirstIndex += static_cast<uint32>(Group);
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				ManyPrepared.push_back(Prepared[Index]);
				ManyResolved.Get(PassType).AddCachedMeshDrawCommand(GroupDraw, {}, static_cast<uint32>(ManyPrepared.size() - 1), static_cast<int32>(Group));
			}
		}
		const auto ManyPlan = BuildTestInstanceCullingPlan(Manager, ManyPrepared, ManyResolved, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
		ASSERT_TRUE(ManyPlan);
		ASSERT_EQ(ManyPlan->GetArguments().size(), MaximumGroups);
		EXPECT_EQ(Admission.OverflowCandidates, 64u);
		for (size_t Group = 0; Group < MaximumGroups; ++Group)
		{
			EXPECT_EQ(ManyPlan->GetArguments()[Group].FirstInstance, Group * 64);
			EXPECT_EQ(ManyPlan->GetGenericLoadBalancer().GetItems()[Group].GetPayload(), Group);
			EXPECT_EQ(ManyPlan->GetGenericLoadBalancer().GetItems()[Group].GetBatchPrefix(), 0u);
		}
	}
	{
		auto Small = Prepared;
		Small.pop_back();
		const auto SmallPlan = BuildTestInstanceCullingPlan(Manager, Small, Resolved, View);
		ASSERT_TRUE(SmallPlan);
		EXPECT_EQ(SmallPlan->GetCandidateCount(), 63u);
		Small.clear();
		EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Small, Resolved, View));
	}

    {
        auto Foreign = MakeTestMeshDrawCommands(Prepared, Resolved);
        FGPUSceneDynamicContext Other;
        Foreign.GPUSceneView.Context = &Other;
        EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Prepared, Foreign, View,
            FInstanceCullingContext::MaximumGeneratedBytes, &Admission));
        EXPECT_EQ(Admission.IncompatibleCandidates, 64u);

        auto Invalid = Prepared;
        Invalid[0].SceneData.InstanceId = 64;
        const auto Partial = BuildTestInstanceCullingPlan(Manager, Invalid, Resolved, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
        ASSERT_TRUE(Partial);
        EXPECT_EQ(Partial->GetCandidateCount(), 63u);
        EXPECT_EQ(Admission.PreparationUnavailableCandidates, 1u);
        auto Unsupported = Prepared;
        for (auto& Instance : Unsupported) Instance.Metadata = {.bSupportsGBuffer = true};
        EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Unsupported, Resolved, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission));
        EXPECT_EQ(Admission.IncompatibleCandidates, 64u);
    }

	for (auto& Instance : Prepared) Instance.Metadata = {.bSupportsGBuffer = true};
	EXPECT_FALSE(BuildTestInstanceCullingPlan(
		Manager, Prepared, Resolved, View));
	// Translating the whole scene by a huge origin must not collapse GPU bounds.
	View.ViewLocation = FVector3{1099511627776.0, -1099511627776.0, 1099511627776.0};
	View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
	for (auto& Instance : Prepared) Instance.Metadata.Culling = EMeshInstanceCulling::Optional;
	const auto TranslatedPlan = BuildTestInstanceCullingPlan(Manager, Prepared, Resolved, View);
	ASSERT_TRUE(TranslatedPlan);
	ASSERT_EQ(TranslatedPlan->GetCandidateCount(), Plan->GetCandidateCount());
	ASSERT_EQ(TranslatedPlan->GetGenericLoadBalancer().GetItems().size(), Plan->GetGenericLoadBalancer().GetItems().size());
	for (size_t Index = 0; Index < Plan->GetGenericLoadBalancer().GetItems().size(); ++Index)
	{
		EXPECT_EQ(TranslatedPlan->GetGenericLoadBalancer().GetItems()[Index], Plan->GetGenericLoadBalancer().GetItems()[Index]);
	}

}

TEST_F(FRendererSceneContractTests, VertexLayoutSeparatesFactorySlotsAndReusesMaterialMetadata)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	const FShaderParameterBinding Spline{.Name = "SplineMesh", .SetIndex = 1, .BindingIndex = 3,
		.Type = ERHIBindingType::UniformBufferDynamic, .OwnerName = "VertexFactory"};
	const FMaterialShaderBinding Material{.Name = "Material", .OwnerName = "Material", .SetIndex = 2,
		.BindingIndex = 3, .RuntimeType = ERHIBindingType::UniformBufferDynamic};
	FMaterialShaderBinding Accepted[] = {
		{.Name = "SplineMesh", .OwnerName = "VertexFactory", .SetIndex = 1, .BindingIndex = 3,
			.RuntimeType = ERHIBindingType::UniformBufferDynamic}, Material,
		{.Name = "MaterialView", .OwnerName = "View", .SetIndex = 0, .BindingIndex = 3,
			.RuntimeType = ERHIBindingType::UniformBufferDynamic, .Scope = EShaderParameterBindingScope::Pass}};
	const auto Factory = FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Factory);
	const auto* Type = Factory->GetShaderType(MaterialMeshPassForward);
	ASSERT_TRUE(Type);
	FShaderReflectionData Reflection;
	for (const auto& Binding : Accepted)
		Reflection.ResourceBindings.push_back({.Name = Binding.Name, .StageFlags = EShaderStageFlags::Vertex,
			.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex, .Type = Binding.Type});
	const FMaterialShaderParameters Parameters(Accepted);
	const auto Create = [&] {
		return Type->CreateShaderInstance(nullptr, Reflection, INDEX_NONE_U32, 0, &Factory->GetType(), &Parameters);
	};
	EXPECT_FALSE(Type->CreateShaderInstance(nullptr, Reflection, INDEX_NONE_U32, 0, nullptr, &Parameters));
	auto Created = Create();
	ASSERT_TRUE(Created) << Created.error();
	const auto* Vertex = dynamic_cast<const FMeshMaterialShader*>(Created->get());
	ASSERT_TRUE(Vertex);
	const auto Fields = Vertex->GetVertexFactoryParameters();
	ASSERT_EQ(Fields.size(), 1u);
	EXPECT_EQ(Fields.front().Name, Spline.Name);
	EXPECT_EQ(Fields.front().SetIndex, Spline.SetIndex);
	EXPECT_EQ(Fields.front().BindingIndex, Spline.BindingIndex);
	EXPECT_EQ(Vertex->GetReflection().ResourceBindings.front().Type, ERHIBindingType::UniformBuffer);
	EXPECT_EQ(Vertex->GetBindingLayout().GetReflection().ResourceBindings.front().Type, ERHIBindingType::UniformBufferDynamic);
	EXPECT_FALSE(std::ranges::contains(Vertex->GetParameterBindings(), Spline.Name, &FShaderParameterBinding::Name));
	const auto& Layout = Vertex->GetMaterialBindingLayout();
	ASSERT_TRUE(Layout.IsValid());
	ASSERT_EQ(Layout.GetEntries().size(), 2u);
	const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
	const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
		"VertexMaterial", 64, 16, EBufferUsageFlags::UniformBuffer));
	for (uint32 Offset : {0u, 16u})
	{
		FMeshDrawShaderBindings Base;
		Base.Shader = Shader.GetReference();
		const auto Draw = PrepareMeshVertexMaterial(Layout, std::move(Base), {Buffer.GetReference(), Offset, 32}, {});
		ASSERT_TRUE(Draw);
		ASSERT_EQ(Draw.GetResources().size(), 1u);
		EXPECT_EQ(Draw.GetResources().front().SetIndex, 2u);
		EXPECT_EQ(Draw.GetResources().front().Offset, Offset);
		ASSERT_EQ(Draw.LateBindings.size(), 1u);
	}
	Accepted[0].OwnerName = "Material";
	EXPECT_FALSE(Create());
	EXPECT_EQ(Vertex->GetVertexFactoryParameters().front().OwnerName, "VertexFactory");
	EXPECT_EQ(&Layout, &Vertex->GetMaterialBindingLayout());
	Accepted[0].OwnerName = "VertexFactory";
	Reflection.ResourceBindings[0].BindingIndex = 8;
	EXPECT_FALSE(Create());
	Accepted[0].BindingIndex = 8;
	auto Replacement = Create();
	ASSERT_TRUE(Replacement) << Replacement.error();
	const auto* Rebound = dynamic_cast<const FMeshMaterialShader*>(Replacement->get());
	ASSERT_TRUE(Rebound);
	ASSERT_EQ(Rebound->GetVertexFactoryParameters().size(), 1u);
	EXPECT_EQ(Rebound->GetVertexFactoryParameters().front().BindingIndex, 8u);
	EXPECT_EQ(Fields.front().BindingIndex, 3u);
}

TEST_F(FRendererSceneContractTests, PreparedSurfaceBindingsClearPreviousPayloadOnFailure)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	FShaderReflectionData Reflection;
	Reflection.ResourceBindings = {{.Name = "Material", .SetIndex = 2, .BindingIndex = 11,
		.Type = ERHIBindingType::UniformBuffer}};
	auto Schema = BuildShaderParameterSchema(*FSurfaceParameterProviders::GetParametersMetadata());
    ASSERT_TRUE(Schema);
    std::erase_if(Schema->Fields, [](const auto& F) { return F.ShaderName != "Material"; });
    Schema = CanonicalizeShaderParameterSchema(std::move(*Schema)); ASSERT_TRUE(Schema);
    const auto Accepted = DescribeMaterialShaderBindings(Reflection, *Schema); ASSERT_TRUE(Accepted);
    const FMaterialShaderBindingLayout Layout(*Accepted, ResolveSurfaceBinding);
	FMeshDrawShaderBindings Bindings;
	const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
	const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
		"PreparedSurface", 64, 16, EBufferUsageFlags::UniformBuffer));
	const FRHIUniformBufferRange Range{Buffer.GetReference(), 16, 32};
	ASSERT_TRUE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		Range, {}, {}, Bindings));
	ASSERT_EQ(Bindings.GetResources().size(), 1u);
	EXPECT_EQ(Bindings.GetResources()[0].SetIndex, 2u);
	EXPECT_EQ(Bindings.GetResources()[0].BindingIndex, 11u);
	EXPECT_EQ(Bindings.GetResources()[0].Offset, 16u);
	EXPECT_EQ(Bindings.GetResources()[0].Resource, Buffer.GetReference());
	EXPECT_FALSE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Buffer.GetReference(), 48, 32}, {}, {}, Bindings));
	EXPECT_EQ(Bindings.GetShader(), nullptr);
	EXPECT_TRUE(Bindings.GetResources().empty());
	FRHICommandList Commands;
	const auto Uniform = Commands.CreateUniformBuffer({64}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(64));
	ASSERT_TRUE(Uniform);
	ASSERT_TRUE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Uniform.GetReference(), 16, 32}, {}, {}, Bindings));
	ASSERT_EQ(Bindings.GetResources().size(), 1u);
	EXPECT_EQ(Bindings.GetResources()[0].Resource, Uniform.GetReference());
	EXPECT_EQ(Bindings.GetResources()[0].Offset, 16u);
	EXPECT_EQ(Bindings.GetResources()[0].Size, 32u);
	EXPECT_FALSE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Uniform.GetReference(), 48, 32}, {}, {}, Bindings));
	EXPECT_EQ(Bindings.GetShader(), nullptr);
	EXPECT_TRUE(Bindings.GetResources().empty());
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



TEST_F(FRendererSceneContractTests, DynamicDrawListContextBuildsInStableStorageBeforePublication)
{
    using namespace Durin; using namespace RendererPrivate;
    constexpr auto PassType = EMeshPipelinePass::Forward;
    FMeshPassShaderBindings Pipeline;
    FMeshMaterialUniforms Material;
    FMeshDrawCommandBuildInput Input{nullptr, {}, nullptr, Pipeline, Material};
    FMeshDrawCommand Initializer;
    Input.FirstInstanceInput = 7;
    FMeshDrawCommandPassSet View;
    auto& Pass = View.Get(PassType);
    const FMeshDrawCommand* Stored = nullptr;
    {
        FDynamicPassMeshDrawListContext Context(Pass);
        Initializer.CachedPipelineId = Pass.GetPipelineStateId({});
        auto& Command = Context.AddCommand(Initializer);
        EXPECT_NE(&Command, &Initializer);
        EXPECT_TRUE(Pass.GetMeshDrawCommands().empty());
        // Later allocations and an abandoned build cannot move or publish this command.
        for (uint32 Index = 0; Index < 2048; ++Index) Context.AddCommand(Initializer);
        EXPECT_FALSE(Command.bFinalized); Command.DepthBias = {1.f, 2.f, 3.f};
        Context.FinalizeCommand(Input, Command);
        EXPECT_TRUE(Command.bFinalized);
        ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
        Stored = &Command;
        EXPECT_EQ(Pass.GetMeshDrawCommands().front().Command, Stored);
        EXPECT_EQ(Pass.GetMeshDrawCommands().front().FirstInstanceInput, 7u);
        EXPECT_FALSE(Initializer.bFinalized);
    }
    // Moving the view preserves the pass and its commands after the build context expires.
    const auto Moved = std::move(View);
    ASSERT_EQ(&Moved.Get(PassType), &Pass);
    ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
    EXPECT_EQ(Pass.GetMeshDrawCommands().front().Command, Stored);
    const auto& Visible = Pass.GetMeshDrawCommands().front();
    EXPECT_EQ(Visible.PrimitiveIdBufferOffset, INDEX_NONE_U32);
    EXPECT_EQ(Stored->DepthBias, (std::array<float, 3>{1.f, 2.f, 3.f}));
}

TEST_F(FRendererSceneContractTests, BasePassPermutationsShareResourceIndicesAcrossDescriptorLayouts)
{
    using namespace Durin;
    using namespace RendererPrivate;
    const auto Member = [](const char* Name, uint32 Location, ERHIBindingType Type) {
        return FMaterialShaderBinding{.Name = Name, .OwnerName = "Pass", .SetIndex = 1, .BindingIndex = Location,
            .Type = Type, .RuntimeType = Type, .Scope = EShaderParameterBindingScope::Pass};
    };
    const std::array Forward{
        Member("DirectionalShadowSampler", 7, ERHIBindingType::Sampler),
        Member("LocalLights", 3, ERHIBindingType::BufferSRV),
        Member("EnvironmentIrradiance", 5, ERHIBindingType::Texture)};
    const std::array Water{
        Member("EnvironmentIrradiance", 2, ERHIBindingType::Texture),
        Member("DirectionalShadowSampler", 4, ERHIBindingType::Sampler)};
    const FMaterialShaderBindingLayout A(Forward, ResolveSurfaceBinding), B(Water, ResolveSurfaceBinding);
    ASSERT_TRUE(A.IsValid() && B.IsValid());
    for (const auto& Entry : A.GetEntries()) {
        EXPECT_EQ(Entry.StaticSlot, ERHIUniformBufferStaticSlot::BasePass);
        EXPECT_NE(Entry.StaticResourceIndex, INDEX_NONE_U32);
    }
    EXPECT_EQ(A.GetEntries()[0].StaticResourceIndex, B.GetEntries()[1].StaticResourceIndex);
    EXPECT_EQ(A.GetEntries()[2].StaticResourceIndex, B.GetEntries()[0].StaticResourceIndex);
    EXPECT_NE(A.GetEntries()[1].StaticResourceIndex, A.GetEntries()[2].StaticResourceIndex);
}

TEST_F(FRendererSceneContractTests, ShaderBindingsRecordOnlyChangedSlotsAndRespectCacheReset)
{
    using namespace Durin; using namespace RendererPrivate;
    FRHICommandList Commands;
    Commands.SwitchPipeline(ERHIPipeline::Graphics);
    const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
    const auto A = Commands.CreateUniformBuffer({32}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(32));
    const auto B = Commands.CreateUniformBuffer({32}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(32));
    FMeshDrawShaderBindings Material, Pass;
    Material.Shader = Pass.Shader = Shader.GetReference();
    Material.Parameters = {{A.GetReference(), 1, 0, 0, ERHIBindingType::UniformBuffer, 0, 32}};
    constexpr auto View = ERHIUniformBufferStaticSlot::View;
    constexpr auto BasePass = ERHIUniformBufferStaticSlot::BasePass;
    Pass.LateBindings = {{View, 0, 0}, {BasePass, 0, 1}};
    FShaderBindingState State;
    Commands.SetStaticUniformBuffer(View, A.GetReference());
    EXPECT_FALSE(Pass.SetOnCommandList(Commands, State));
    Commands.SetStaticUniformBuffer(BasePass, B.GetReference());
    const auto Before = Commands.WaitAndGetNumRecordedCommands();
    ASSERT_TRUE(Material.SetOnCommandList(Commands, State));
    ASSERT_TRUE(Pass.SetOnCommandList(Commands, State));
    EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Before + 2);
    Material.SetOnCommandList(Commands, State); Pass.SetOnCommandList(Commands, State);
    EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Before + 2);
    Material.Parameters[0].Resource = B.GetReference();
    Material.SetOnCommandList(Commands, State); Pass.SetOnCommandList(Commands, State);
    EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Before + 3);
    State = {};
    Material.SetOnCommandList(Commands, State); Pass.SetOnCommandList(Commands, State);
    EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Before + 5);
    Commands.SetStaticUniformBuffer(View, B.GetReference());
    ASSERT_TRUE(Pass.SetOnCommandList(Commands, State));
    ASSERT_EQ(State.Changed.size(), 1u);
    EXPECT_EQ(State.Changed[0].BindingIndex, 0u);
    Commands.SetStaticUniformBuffer(BasePass, A.GetReference());
    ASSERT_TRUE(Pass.SetOnCommandList(Commands, State));
    ASSERT_EQ(State.Changed.size(), 1u);
    EXPECT_EQ(State.Changed[0].BindingIndex, 1u);

    FMeshDrawShaderBindings Picking;
    Picking.Shader = Shader.GetReference();
    Picking.LateBindings = {{FMeshDrawShaderBindings::FDrawUniform{32}, 0, 2}};
    EXPECT_FALSE(Picking.SetOnCommandList(Commands, State));
    FRHIUniformBufferRange Token{A.GetReference(), 0, 16};
    EXPECT_FALSE(Picking.SetOnCommandList(Commands, State, &Token));
    Token.Size = 32;
    ASSERT_TRUE(Picking.SetOnCommandList(Commands, State, &Token));
    ASSERT_EQ(State.Changed.size(), 1u);
    EXPECT_EQ(State.Changed.front().Resource, A.GetReference());
    Token.Buffer = B.GetReference();
    ASSERT_TRUE(Picking.SetOnCommandList(Commands, State, &Token));
    ASSERT_EQ(State.Changed.size(), 1u);
    EXPECT_EQ(State.Changed.front().Resource, B.GetReference());
    EXPECT_TRUE(Picking.GetResources().empty());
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
			AddTestMeshDrawCommand(Pass, std::move(Command), {}, Pass.AddInstance({
				.SceneData = {Id}, .Metadata = {.BasePass = EMeshBasePass::Translucent},
				.SortDepth = Id == 3 ? 10.0 : 20.0, .PrimitiveId = Id}));
		}
		FRDGBuilder Graph;
		ASSERT_TRUE(SetupMeshDrawCommands(Graph, Passes, Submission, false, 4));
		const auto Instances = Pass.GetInstances();
		ASSERT_EQ(Instances.size(), 3u);
		for (uint32 I = 0; I < 3; ++I) EXPECT_EQ(Instances[I].PrimitiveId, I + 1);
	});
	FlushRenderingCommands();
}
