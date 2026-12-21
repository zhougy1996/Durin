#include "RenderingThreadTest.h"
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
        static auto SetDispatched(FInstanceCullingContext& Context, bool Value) -> void { Context.bDispatched = Value; }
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
		EXPECT_EQ(EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::CachedMeshCommands),
			Pass != EMeshPipelinePass::HitProxy);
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
		FRegisterPassProcessorCreateFunction Mobile(Create, EShadingPath::Mobile, Pass, EMeshPassFlags::CachedMeshCommands, 17);
		ASSERT_TRUE(Mobile.IsRegistered());
		EXPECT_EQ(FPassProcessorManager::GetPassFlags(EShadingPath::Mobile, Pass), EMeshPassFlags::CachedMeshCommands);
		EXPECT_EQ(FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass), EMeshPassFlags::None);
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
            FPreparedStaticMeshPrimitive Primitive; FPreparedStaticMeshDraw Draw;
            FResolvedStaticMeshView::FMaterialUniform Uniform;
            const FMeshDrawCommandBuildInput Input{Primitive, Draw, {}, Uniform};
            FParallelMeshDrawCommandPass Published(Pass);
            FDynamicPassMeshDrawListContext Context(Published);
            Processor.SetDrawListContext(&Context);
            const auto Result = Processor.BuildMeshDrawCommands(Batch, Input);
            EXPECT_EQ(Result.Status, Relevant ? EShaderBuildStatus::Error : EShaderBuildStatus::Ok);
            if (Relevant) {
                EXPECT_EQ(Result.Error, "Mesh bindings require an admitted draw and prepared pipeline.");
            } else {
                EXPECT_TRUE(Result.Error.empty());
            }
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
        auto Description = std::make_shared<FMeshDrawDescription>();
        Description->PipelineKey.FactoryKey = Binding->GetFactoryKey(); Description->PipelineKey.LayoutKey = Binding->GetLayoutKey();
        FPreparedStaticMeshPrimitive Primitive; Primitive.CollectedBinding = Binding;
        FPreparedStaticMeshDraw Draw; Draw.Command = Description; Draw.MaterialUniformIndex = 0;
        auto Pipeline = FMeshPassShaderBindings(EMeshPipelinePass::GBuffer);
        FResolvedStaticMeshView::FMaterialUniform Material;
        FMeshDrawCommandBuildInput Input{Primitive, Draw, Pipeline, Material};
        const FMeshPassProcessorBatch Batch{FMaterialStaticProperties{}, *Factory,
            {Description->PipelineKey.Rasterizer, Description->PipelineKey.Depth, Description->PipelineKey.ColorBlend}, Description->PipelineKey.Topology, {}};
        auto ProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward); auto& Processor = *ProcessorInstance;
        FCachedMeshDrawCommandStorage Persistent;
        FCachedPassMeshDrawListContextDeferred Cached;
        Processor.SetDrawListContext(&Cached);
        const auto CachedResult = Processor.BuildMeshDrawCommands(Batch, Input);
        EXPECT_EQ(CachedResult.Status, EShaderBuildStatus::Error); EXPECT_EQ(Persistent.Num(), 0u);
        Pipeline = FMeshPassShaderBindings(EMeshPipelinePass::Forward);
        FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::Forward);
        FDynamicPassMeshDrawListContext Dynamic(Pass);
        Processor.SetDrawListContext(&Dynamic);
        // Reuse one destination across failed batches; neither failure publishes a command.
        for (uint32 Index = 0; Index < 2; ++Index) {
            Draw.ResolvedIndex = Index;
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
    auto MakeTestMeshDrawCommands(const Durin::FPreparedStaticMeshView& Prepared, const Durin::FResolvedStaticMeshView& Source)
        -> Durin::FResolvedStaticMeshView
    {
        using namespace Durin; using namespace RendererPrivate;
        FResolvedStaticMeshView Result;
        Result.Draws.reserve(Source.Draws.size());
        for (const auto& Draw : Source.Draws) Result.Draws.emplace_back().bReady = Draw.bReady;
        Result.GPUScenePrimitives = Source.GPUScenePrimitives;
        const auto Original = Source.GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer).GetMeshDrawCommands();
        for (uint32 Index = 0; Index < Prepared.GetNumSections(); ++Index)
        {
            const auto Found = std::ranges::find(Original, Index, &FVisibleMeshDrawCommand::SourceDrawIndex);
            auto Command = *(Found == Original.end() ? Original.front().Command : Found->Command);
            AddTestMeshDrawCommand(Result.GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer), std::move(Command), Index);
        }
        return Result;
    }
    auto PrepareTestMeshDrawCommands(Durin::FRDGBuilder& Graph, const Durin::FPreparedStaticMeshView& Prepared, const Durin::FResolvedStaticMeshView& Source)
        -> Durin::FResolvedStaticMeshView
    {
        auto Result = MakeTestMeshDrawCommands(Prepared, Source);
        require(Durin::RendererPrivate::SetupMeshDrawCommands(Graph, Prepared, Result, *Source.GPUScenePrimitives.Context, false, 64));
        return Result;
    }
    auto BuildTestInstanceCullingPlan(Durin::FInstanceCullingManager& Manager, const Durin::FPreparedStaticMeshView& Prepared, const Durin::FResolvedStaticMeshView& Resolved,
        const Durin::FSceneView& View,
        size_t Budget = Durin::FInstanceCullingContext::MaximumGeneratedBytes,
        Durin::FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr) -> std::shared_ptr<Durin::FInstanceCullingContext>
    {
        auto Context = Manager.CreateContext(Manager.RegisterView(View), Durin::RendererPrivate::EMeshPipelinePass::GBuffer);
        Durin::FRDGBuilder Graph;
        const auto Ready = PrepareTestMeshDrawCommands(Graph, Prepared, Resolved);
        const auto Span = Ready.GetMeshDrawCommandPass(Durin::RendererPrivate::EMeshPipelinePass::GBuffer).GetMeshDrawCommands();
        Durin::RendererPrivate::FMeshCommandOneFrameArray Commands(Span.begin(), Span.end());
        return Context->SetupDrawCommands(Commands, Durin::RendererPrivate::BuildMeshDrawCommandCullingPayloads(Prepared, Ready),
            Ready.GPUScenePrimitives.Context, Diagnostics, false, Budget) ? Context : nullptr;
    }
}

namespace
{
    class FTestMeshDeclaration final : public Durin::FRHIVertexDeclaration
    {
        Durin::FVertexDeclarationElementList Elements;
        auto GetElements() const -> const Durin::FVertexDeclarationElementList& override { return Elements; }
    };
}
TEST_F(FRendererSceneContractTests, GBufferGPUCullingPlanPreservesIndexedArguments)
{
	using namespace Durin;
	FPreparedStaticMeshView Prepared;
	Prepared.Primitives.push_back({
		.VertexDomain = EVertexDeformationDomain::Local,
		.WorldBounds = FBox(FVector3(-2.0), FVector3(2.0))});
	Prepared.Primitives[0].LocalToWorld = Math::ScaleMatrix(FVector3(0.5, 1.0, 1.0));
	auto Command = std::make_shared<FMeshDrawDescription>();
	Command->bSupportsGBuffer = true;
	Command->Geometry = {.bIndexed = true, .ElementCount = 36,
		.FirstElement = 7, .VertexOffset = -2};
	Prepared.Opaque.push_back({.Command = Command, .ResolvedIndex = 0,
		.PrimitiveIndex = 0});
	FResolvedStaticMeshView Resolved;
	Resolved.Draws.resize(1);
	Resolved.Draws[0].bReady = true;

	auto GPUCommand = std::make_shared<RendererPrivate::FMeshDrawCommand>();
	const auto FragmentShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
	GPUCommand->FragmentBindings.Shader = FragmentShader.GetReference();
	RendererPrivate::FGraphicsMinimalPipelineStateInitializer PipelineInitializer;
    PipelineInitializer.VertexDeclaration = new FTestMeshDeclaration;
    auto Pipeline = RendererPrivate::FMeshPassShaderBindings(RendererPrivate::EMeshPipelinePass::GBuffer, std::move(PipelineInitializer));
    const auto IndexBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("CullingIndices", 256, 4, EBufferUsageFlags::IndexBuffer));
    GPUCommand->IndexBuffer = IndexBuffer; GPUCommand->DrawParameters = Command->Geometry.GetIndexedDrawArguments();
    GPUCommand->CachedPipelineId = Pipeline.GetPipelineId(); GPUCommand->bFinalized = true;
	RendererPrivate::AddTestMeshDrawCommand(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()), std::move(*GPUCommand), 0);
	Prepared.Primitives[0].CollectedBinding = std::make_shared<FStaticMeshBatchBinding>();

    FGPUSceneDynamicContext SceneData;
    Resolved.GPUScenePrimitives.Context = &SceneData;
    Resolved.GPUScenePrimitives.Records.push_back({0, 0});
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
		Prepared.Primitives.push_back(Prepared.Primitives[0]);
		Prepared.Primitives.back().WorldBounds = FBox(
			FVector3(static_cast<double>(Index * 4), -1.0, -1.0),
			FVector3(static_cast<double>(Index * 4 + 2), 1.0, 1.0));
		Prepared.Opaque.push_back({.Command = Command,
			.ResolvedIndex = static_cast<uint32>(Index),
			.PrimitiveIndex = static_cast<uint32>(Index)});
		Resolved.Draws.emplace_back().bReady = true;
        Resolved.GPUScenePrimitives.Records.push_back({static_cast<uint32>(Index), static_cast<uint32>(Index)});
	}
    for (const bool bMerge : {false, true})
    {
        auto Ready = MakeTestMeshDrawCommands(Prepared, Resolved);
        auto& Pass = Ready.GetMeshDrawCommandPass(Pipeline.GetPass());
        FRDGBuilder SetupGraph;
        ASSERT_TRUE(RendererPrivate::SetupMeshDrawCommands(SetupGraph, Prepared, Ready, SceneData, bMerge, 64,
            Manager.CreateContext(Manager.RegisterView(View), Pipeline.GetPass())));
        const auto* Context = Pass.GetInstanceCullingContext();
        ASSERT_TRUE(Context); EXPECT_EQ(Context->GetCandidateCount(), 0u);
        ASSERT_EQ(Pass.GetMeshDrawCommands().size(), bMerge ? 1u : 64u);
        for (uint32 Source = 0; Source < 64; ++Source)
            EXPECT_EQ(Pass.GetVisibleForSource(Source), &Pass.GetMeshDrawCommands()[bMerge ? 0 : Source]);
        EXPECT_EQ(Pass.GetBasePassRange(EMeshBasePass::Opaque).NumCommands, bMerge ? 1u : 64u);
        EXPECT_FALSE(Ready.DirectInstanceIds);
        ASSERT_EQ(Context->GetRuns().size(), 1u);
        EXPECT_TRUE(Context->GetArguments().empty());
        if (bMerge)
        {
            const auto& Leader = Pass.GetMeshDrawCommands().front();
            EXPECT_EQ(Leader.InstanceIdStream, FInstanceCullingDrawParams::Visible);
            EXPECT_EQ(Leader.PrimitiveIdBufferOffset, 0u);
            EXPECT_EQ(Leader.NumInstances, 64u);
        }
        EXPECT_EQ(Context->GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
    }

	// Expanded ISM draws still require per-instance visibility.
	for (uint32 Index = 0; Index < Prepared.Primitives.size(); ++Index)
		Prepared.Primitives[Index].InstanceSceneDataId = {Index + 1};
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
    ASSERT_EQ(Plan->GetRuns().size(), 1u);
    EXPECT_EQ(Plan->GetRuns().front().FirstInstance, 0u);
    EXPECT_EQ(Plan->GetRuns().front().GetArgumentIndex(), 0u);
    EXPECT_EQ(Plan->GetRuns().front().GetFirstCandidate(), 0u);
    // Equivalent independent wrappers must group by effective state. Preserve
    // prepared order: an incompatible middle draw splits the run.
    {
        FRDGBuilder SetupGraph;
        auto Ready = PrepareTestMeshDrawCommands(SetupGraph, Prepared, Resolved);
        const auto Span = Ready.GetMeshDrawCommandPass(Pipeline.GetPass()).GetMeshDrawCommands();
        RendererPrivate::FMeshCommandOneFrameArray Visible(Span.begin(), Span.end());
        auto Sources = RendererPrivate::BuildMeshDrawCommandCullingPayloads(Prepared, Ready);
        std::vector<RendererPrivate::FMeshDrawCommand> Commands(Visible.size(), *Visible.front().Command);
        for (size_t Index = 0; Index < Visible.size(); ++Index) {
            RendererPrivate::FGraphicsMinimalPipelineStateInitializer Initializer{.VertexDeclaration = new FTestMeshDeclaration};
            Commands[Index].CachedPipelineId = RendererPrivate::FMeshPassShaderBindings(Pipeline.GetPass(), std::move(Initializer)).GetPipelineId(); Visible[Index].Command = &Commands[Index];
        }
        auto Context = Manager.CreateContext(Manager.RegisterView(View), Pipeline.GetPass());
        const auto OriginalVisible = Visible;
        EXPECT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        ASSERT_EQ(Visible.size(), 1u); EXPECT_EQ(Visible[0].NumSourceDraws, 64u);
        Visible = OriginalVisible;
        EXPECT_EQ(Context->GetArguments().size(), 1u); EXPECT_EQ(Context->GetCandidateCount(), 64u);
        Visible[32].DepthBias[0] = 1.f;
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        ASSERT_EQ(Visible.size(), 3u);
        EXPECT_EQ(Visible[1].NumSourceDraws, 1u);
        Visible = OriginalVisible;
        Visible[32].DepthBias[0] = 0.f; Commands[32].FragmentBindings.Shader = nullptr;
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData));
        EXPECT_EQ(Context->GetCandidateCount(), 63u);
        Visible = OriginalVisible;
        Commands[32].FragmentBindings.Shader = FragmentShader;
        Visible.push_back(Visible.back()); ++Visible.back().SourceDrawIndex;
        Sources.push_back(Sources.back()); Sources.back().bSupportsInstanceCulling = false;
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
        const auto InvalidSubset = Context->SubmitDrawCommands(Visible, {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(InvalidSubset.bComplete); EXPECT_EQ(InvalidSubset.NativeSubmissions, 0u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, false);
        EXPECT_FALSE(Context->IsCullingDispatched());
        EXPECT_EQ(Context->GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
        // A second GPU group is command 1 in the final array, not a skipped member of group 0.
        Visible = OriginalVisible;
        for (auto Item : OriginalVisible) { Sources.push_back(Sources[Item.SourceDrawIndex]); Item.SourceDrawIndex += 64; Item.DepthBias[0] = 1.f; Visible.push_back(Item); }
        ASSERT_TRUE(Context->SetupDrawCommands(Visible, Sources, &SceneData)); ASSERT_EQ(Visible.size(), 2u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, true);
        const auto Subset = Context->SubmitDrawCommands(Visible, {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(Subset.bComplete); EXPECT_EQ(Subset.Attempted, 64u); EXPECT_EQ(Subset.Rejected, 64u);
        EXPECT_EQ(Subset.Successful, 0u); EXPECT_EQ(Subset.NativeSubmissions, 0u);
        Durin::FInstanceCullingContextTestAccess::SetDispatched(*Context, false);
        // A planned indirect group cannot draw its leader as a direct instance range.
        const auto Undispatched = Context->SubmitDrawCommands(Visible, {}, 1, 1, FRHICommandListImmediate::Get());
        EXPECT_FALSE(Undispatched.bComplete);
        EXPECT_EQ(Undispatched.Rejected, 64u);
        EXPECT_EQ(Undispatched.NativeSubmissions, 0u);
    }
	const size_t ExactBudget = Plan->GetCullingBufferBytes();
	EXPECT_EQ(ExactBudget, 64u * sizeof(uint32) + sizeof(FInstanceCullingRun) + 16u + sizeof(FRHIDrawIndexedIndirectArguments));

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
		const size_t MaximumGroups = std::min(FInstanceCullingContext::MaximumGeneratedBytes / ExactBudget, FInstanceCullingContext::MaximumCandidates / 64);
		for (size_t Group = 1; Group <= MaximumGroups; ++Group)
		{
			auto GroupCommand = std::make_shared<FMeshDrawDescription>(*Command);
            auto GroupDraw = *Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()).GetMeshDrawCommands().front().Command;
            std::get<FRHIDrawIndexedArguments>(GroupDraw.DrawParameters).FirstIndex += static_cast<uint32>(Group);
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				auto Draw = Prepared.Opaque[Index];
				Draw.Command = GroupCommand;
				Draw.ResolvedIndex = static_cast<uint32>(ManyResolved.Draws.size());
				ManyPrepared.Opaque.push_back(Draw);
				ManyResolved.Draws.emplace_back().bReady = Resolved.Draws[Index].bReady;
                RendererPrivate::AddTestMeshDrawCommand(ManyResolved.GetMeshDrawCommandPass(Pipeline.GetPass()), GroupDraw, Draw.ResolvedIndex);
			}
		}
		const auto ManyPlan = BuildTestInstanceCullingPlan(Manager, ManyPrepared, ManyResolved, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
		ASSERT_TRUE(ManyPlan);
		ASSERT_EQ(ManyPlan->GetArguments().size(), MaximumGroups);
		EXPECT_EQ(Admission.OverflowCandidates, 64u);
		for (size_t Group = 0; Group < MaximumGroups; ++Group)
		{
			EXPECT_EQ(ManyPlan->GetArguments()[Group].FirstInstance, Group * 64);
			EXPECT_EQ(ManyPlan->GetRuns()[Group].GetArgumentIndex(), Group);
			EXPECT_EQ(ManyPlan->GetRuns()[Group].GetFirstCandidate(), Group * 64);
		}
	}
	{
		auto Small = Prepared;
		Small.Opaque.pop_back();
		const auto SmallPlan = BuildTestInstanceCullingPlan(Manager, Small, Resolved, View);
		ASSERT_TRUE(SmallPlan);
		EXPECT_EQ(SmallPlan->GetCandidateCount(), 63u);
		Small.Opaque.clear();
		EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Small, Resolved, View));
	}

    {
        auto Foreign = MakeTestMeshDrawCommands(Prepared, Resolved);
        FGPUSceneDynamicContext Other;
        Foreign.GPUScenePrimitives.Context = &Other;
        EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Prepared, Foreign, View,
            FInstanceCullingContext::MaximumGeneratedBytes, &Admission));
        EXPECT_EQ(Admission.IncompatibleCandidates, 64u);

        auto Invalid = MakeTestMeshDrawCommands(Prepared, Resolved);
        Invalid.GPUScenePrimitives.Records[0].InstanceId = 64;
        const auto Partial = BuildTestInstanceCullingPlan(Manager, Prepared, Invalid, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
        ASSERT_TRUE(Partial);
        EXPECT_EQ(Partial->GetCandidateCount(), 63u);
        EXPECT_EQ(Admission.PreparationUnavailableCandidates, 1u);
        auto InstanceInput = std::make_shared<FStaticMeshBatchBinding>();
        InstanceInput->DeclarationElements[0].InputRate = FRHIVertexElementIdentity::EInputRate::Instance;
        auto Unsupported = Prepared;
        for (auto& Primitive : Unsupported.Primitives) Primitive.CollectedBinding = InstanceInput;
        EXPECT_FALSE(BuildTestInstanceCullingPlan(Manager, Unsupported, Resolved, View, FInstanceCullingContext::MaximumGeneratedBytes, &Admission));
        EXPECT_EQ(Admission.IncompatibleCandidates, 64u);
    }

	for (auto& Primitive : Prepared.Primitives)
		Primitive.VertexDomain = EVertexDeformationDomain::Spline;
	EXPECT_FALSE(BuildTestInstanceCullingPlan(
		Manager, Prepared, Resolved, View));
	// Translating the whole scene by a huge origin must not collapse GPU bounds.
	View.ViewLocation = FVector3{1099511627776.0, -1099511627776.0, 1099511627776.0};
	View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
	for (auto& Primitive : Prepared.Primitives)
	{
		Primitive.VertexDomain = EVertexDeformationDomain::Local;
		Primitive.WorldBounds.Min += View.ViewLocation;
		Primitive.WorldBounds.Max += View.ViewLocation;
		Primitive.LocalToWorld = Math::TranslationMatrix(View.ViewLocation) * Primitive.LocalToWorld;
	}
	const auto TranslatedPlan = BuildTestInstanceCullingPlan(Manager, Prepared, Resolved, View);
	ASSERT_TRUE(TranslatedPlan);
	ASSERT_EQ(TranslatedPlan->GetCandidateCount(), Plan->GetCandidateCount());
	ASSERT_EQ(TranslatedPlan->GetRuns().size(), Plan->GetRuns().size());
	for (size_t Index = 0; Index < Plan->GetRuns().size(); ++Index)
	{
		EXPECT_EQ(TranslatedPlan->GetRuns()[Index].FirstInstance, Plan->GetRuns()[Index].FirstInstance);
		EXPECT_EQ(TranslatedPlan->GetRuns()[Index].PackedOffsets, Plan->GetRuns()[Index].PackedOffsets);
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
		ASSERT_EQ(Draw.StaticBindings.size(), 1u);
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
		Range, {}, {}, {}, Bindings));
	ASSERT_EQ(Bindings.GetResources().size(), 1u);
	EXPECT_EQ(Bindings.GetResources()[0].SetIndex, 2u);
	EXPECT_EQ(Bindings.GetResources()[0].BindingIndex, 11u);
	EXPECT_EQ(Bindings.GetResources()[0].Offset, 16u);
	EXPECT_EQ(Bindings.GetResources()[0].Resource, Buffer.GetReference());
	EXPECT_FALSE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Buffer.GetReference(), 48, 32}, {}, {}, {}, Bindings));
	EXPECT_EQ(Bindings.GetShader(), nullptr);
	EXPECT_TRUE(Bindings.GetResources().empty());
	FRHICommandList Commands;
	const auto Uniform = Commands.CreateUniformBuffer({64}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(64));
	ASSERT_TRUE(Uniform);
	ASSERT_TRUE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Uniform.GetReference(), 16, 32}, {}, {}, {}, Bindings));
	ASSERT_EQ(Bindings.GetResources().size(), 1u);
	EXPECT_EQ(Bindings.GetResources()[0].Resource, Uniform.GetReference());
	EXPECT_EQ(Bindings.GetResources()[0].Offset, 16u);
	EXPECT_EQ(Bindings.GetResources()[0].Size, 32u);
	EXPECT_FALSE(PrepareCompiledSurfaceMaterial(Shader.GetReference(), Layout,
		{Uniform.GetReference(), 48, 32}, {}, {}, {}, Bindings));
	EXPECT_EQ(Bindings.GetShader(), nullptr);
	EXPECT_TRUE(Bindings.GetResources().empty());
}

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

TEST_F(FRendererSceneContractTests, WaterBuildFailurePreservesOnlyTheSurvivingPass)
{
    using namespace Durin; using namespace RendererPrivate;
    using EPass = EMeshPipelinePass;
    EnqueueRenderCommand("RejectWaterPass", [](FRHICommandListImmediate&) {
        const auto Binding = std::make_shared<FStaticMeshBatchBinding>();
        const auto Factory = FindMeshVertexFactory(Binding->GetFactoryKey());
        ASSERT_TRUE(Factory);
        const FMaterialStaticProperties Water{.ShadingModel = EMaterialShadingModel::SingleLayerWater};
        const FMeshPassProcessorBatch Batch{Water, *Factory, {}, EGeometryTopology::TriangleList, {}};
        FResolvedStaticMeshView::FMaterialUniform Material;
        for (const auto First : {EPass::SingleLayerWater, EPass::SingleLayerWaterDepth})
        {
            const auto Other = First == EPass::SingleLayerWater ? EPass::SingleLayerWaterDepth : EPass::SingleLayerWater;
            FPreparedStaticMeshView Prepared;
            auto& Primitive = Prepared.Primitives.emplace_back();
            Primitive.CollectedBinding = Binding;
            Prepared.Opaque.emplace_back();
            FResolvedStaticMeshView Resolved;
            auto& Record = Resolved.Draws.emplace_back();
            Record.bReady = true;
            Record.AddPass(First);
            Record.AddPass(Other);
            Resolved.Observations.ResourcePreparationSuccessfulDraws = 1;
            // No vertex declaration or shader map. Each request fails independently.
            const FDynamicMeshCommandBuildRequest Request{Primitive, Prepared.Opaque, 1, Batch, {}, Material};
            Resolved.GetMeshDrawCommandPass(First).DispatchDynamicMeshDrawCommands({Request});
            EXPECT_EQ(AdmitStaticMeshDraws(Prepared, Resolved), 0u);
            ASSERT_EQ(Prepared.Opaque.size(), 1u);
            EXPECT_TRUE(Record.bReady);
            EXPECT_FALSE(Record.HasPass(First));
            EXPECT_TRUE(Record.HasPass(Other));
            Resolved.GetMeshDrawCommandPass(Other).DispatchDynamicMeshDrawCommands({Request});
            EXPECT_EQ(AdmitStaticMeshDraws(Prepared, Resolved), 1u);
            EXPECT_TRUE(Prepared.Opaque.empty());
            EXPECT_FALSE(Record.bReady);
            EXPECT_EQ(Resolved.Observations.ResourcePreparationRejectedDraws, 1u);
        }
    });
    FlushRenderingCommands();
}

TEST_F(FRendererSceneContractTests, WaterPassesKeepEnumOrderWhenDepthIsPreparedFirst)
{
    using namespace Durin; using namespace RendererPrivate;
    FResolvedMeshDrawRecord Record;
    Record.AddPass(EMeshPipelinePass::SingleLayerWaterDepth);
    EXPECT_FALSE(Record.HasPass(EMeshPipelinePass::SingleLayerWater));
    Record.AddPass(EMeshPipelinePass::SingleLayerWater);
    EXPECT_EQ(std::popcount(Record.PassMask), 2);
    EXPECT_EQ(static_cast<EMeshPipelinePass>(std::countr_zero(Record.PassMask)), EMeshPipelinePass::SingleLayerWater);
    EXPECT_TRUE(Record.HasPass(EMeshPipelinePass::SingleLayerWaterDepth));
    EXPECT_FALSE(Record.HasPass(EMeshPipelinePass::GBuffer));
}

TEST_F(FRendererSceneContractTests, DynamicDrawListContextBuildsInStableStorageBeforePublication)
{
    using namespace Durin; using namespace RendererPrivate;
    constexpr auto PassType = EMeshPipelinePass::Forward;
    auto Pipeline = FMeshPassShaderBindings(PassType);
    FPreparedStaticMeshPrimitive Primitive;
    FPreparedStaticMeshDraw Draw; Draw.ResolvedIndex = 7;
    FResolvedStaticMeshView::FMaterialUniform Material;
    FMeshDrawCommandBuildInput Input{Primitive, Draw, Pipeline, Material};
    FMeshDrawCommand Initializer; Initializer.CachedPipelineId = Pipeline.GetPipelineId();
    Input.InstanceIdOffset = 17;
    FResolvedStaticMeshView View;
    auto& Pass = View.GetMeshDrawCommandPass(PassType);
    const FMeshDrawCommand* Stored = nullptr;
    {
        FDynamicPassMeshDrawListContext Context(Pass);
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
        EXPECT_EQ(Pass.GetMeshDrawCommands().front().SourceDrawIndex, 7u);
        EXPECT_FALSE(Initializer.bFinalized);
    }
    // Moving the view preserves the pass and its commands after the build context expires.
    const auto Moved = std::move(View);
    ASSERT_EQ(&Moved.GetMeshDrawCommandPass(PassType), &Pass);
    ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
    EXPECT_EQ(Pass.GetMeshDrawCommands().front().Command, Stored);
    const auto& Visible = Pass.GetMeshDrawCommands().front();
    EXPECT_EQ(Visible.PrimitiveIdBufferOffset, 17u);
    EXPECT_EQ(Stored->DepthBias, (std::array<float, 3>{1.f, 2.f, 3.f}));
}
TEST_F(FRendererSceneContractTests, StaticCommandsAreBorrowedUntilFamilyRecordingEnds)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    EnqueueRenderCommand("StaticDrawSelection", [&](FRHICommandListImmediate&) {
        constexpr auto Pass = EMeshPipelinePass::Forward;
        FStoredCommandSource DrawSource(Pass);
        FPrimitiveSceneInfo Source(FPrimitiveComponentId(1),
            std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxyRef>{}), FMatrix(1.0), Scene.Get());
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
TEST_F(FRendererSceneContractTests, RepublishingStaticMeshesInvalidatesBorrowedBindings)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    EnqueueRenderCommand("RepublishStaticMeshes", [&](FRHICommandListImmediate& Commands) {
        auto Source = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(1), std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxyRef>{}), FMatrix(1.0), Scene.Get());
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
        Member("LocalLights", 3, ERHIBindingType::StorageBuffer),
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
    Pass.StaticBindings = {{View, 0, 0}, {BasePass, 0, 1}};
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
}

TEST_F(FRendererSceneContractTests, ResourceFreeSceneUpdatesPreserveDirtyStaticCommands)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9100),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxyRef>{}), FMatrix(1));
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

TEST_F(FRendererSceneContractTests, StructuralMaterialPublicationInvalidatesOnlyPrimitivesUsingThatProxy)
{
    using namespace Durin; using namespace RendererPrivate;
    FSceneTestOwner Scene;
    FMaterialRenderProxyRef A(new FMaterialRenderProxy), B(new FMaterialRenderProxy);
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9101),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector{A}), FMatrix(1));
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(9102),
        std::make_unique<FStaticCommandTestProxy>(nullptr, std::vector{B}), FMatrix(1));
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
        ASSERT_EQ(DrawLists.MeshPreparation.Find(PreparationKey, Description->Material.get(), Description->MaterialRenderProxy.GetReference()), Description);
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
        EXPECT_FALSE(DrawLists.MeshPreparation.Find(PreparationKey, Description->Material.get(), Description->MaterialRenderProxy.GetReference()));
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

TEST_F(FRendererSceneContractTests, PreparationCacheFollowsSceneAndGenerationLifetime)
{
    using namespace Durin;
    FSceneTestOwner SceneA, SceneB;
    const FPrimitiveComponentId Id(19);
    FSceneInterfaceTestAccess::AddPrimitiveProxy(*SceneA, Id,
        std::make_unique<FStaticMeshSceneProxy>(nullptr, std::vector<FMaterialRenderProxyRef>{}), FMatrix(1));
    const FMeshDrawDescriptionCache::FKey Key{1};
    std::weak_ptr<const FMeshDrawDescription> Lifetime;
    EnqueueRenderCommand("PopulateScenePreparation", [&](FRHICommandListImmediate& Commands) {
        SceneA->UpdateAllPrimitiveSceneInfos();
        auto& A = SceneA->GetCachedMeshDrawCommands(Commands, {}).MeshPreparation;
        auto& B = SceneB->GetCachedMeshDrawCommands(Commands, {}).MeshPreparation;
        auto Description = std::make_shared<FMeshDrawDescription>();
        Lifetime = Description;
        A.Store(Key, Description);
        EXPECT_FALSE(B.Find(Key, Description->Material.get(), Description->MaterialRenderProxy.GetReference()));
        B.Store(Key, Description);
        FRenderResourceGeneration Changed;
        ++Changed.Manual;
        EXPECT_EQ(SceneB->GetCachedMeshDrawCommands(Commands, Changed).MeshPreparation.Num(), 0u);
        EXPECT_EQ(A.Find(Key, Description->Material.get(), Description->MaterialRenderProxy.GetReference()), Description);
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
