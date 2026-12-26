#include "EngineTestEnvironment.h"
#include "VulkanRenderingTest.h"
#include "RHIGlobals.h"
#include "Materials/MaterialInstance.h"
#include "Shader/MaterialShader.h"
#include "PSOPrecache.h"
#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "PSOPrecacheMaterial.h"
#include "PipelineStateCache.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Shader/ShaderCompilerCore.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "StaticMesh/LocalVertexFactory.h"
#include "Rendering/SceneInterface.h"

#include <gtest/gtest.h>

namespace
{
    class FMeshPSOPrecacheVulkanTests : public Durin::Testing::FVulkanRenderingTest
    {
    protected:
        void SetUp() override
        {
            using namespace Durin;
            if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
            ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
            ASSERT_TRUE(RefreshAssetRegistry());
        }
    };
}

TEST_F(FMeshPSOPrecacheVulkanTests, MeshPassDeclarationsReuseCanonicalDeviceLayout)
{
    using namespace Durin; using namespace RendererPrivate;
    auto& Renderer = Rendering->GetRenderer();
    Durin::Testing::FEngineTestEnvironment Env;
    ASSERT_TRUE(Env.InitForRendering(Renderer));
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*DMaterial::GetDefaultMaterial(), Level);
    ASSERT_TRUE(Params);
    Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
    auto Items = Params->Material->GetGameThreadShaderMap()->CollectPSOPrecacheData(*Params);
    auto Layout = Params->VertexFactoryData.GetDefaultVertexElements();
    ASSERT_TRUE(Layout);
    auto Declaration = PipelineStateCache::GetOrCreateVertexDeclaration(*Layout);
    ASSERT_TRUE(Declaration);
    size_t GraphicsCount = 0;
    for (auto& Item : Items)
    {
        if (Item.GetType() != FPSOPrecacheData::EType::Graphics) continue;
        ++GraphicsCount;
        EXPECT_EQ(Item.GetGraphicsInitializer().VertexDeclaration, Declaration.GetReference());
        Item.SetGraphicsInitializer(Item.GetGraphicsInitializer());
        EXPECT_EQ(Item.GetGraphicsInitializer().VertexDeclaration, Declaration.GetReference());
        EXPECT_TRUE(Item.IsValid());
    }
    EXPECT_GT(GraphicsCount, 1u);
    Layout->back().Offset = 1;
    EXPECT_EQ(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout), Declaration);
    (*Layout)[0].Stride += 4;
    EXPECT_NE(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout), Declaration);
    (*Layout)[0].Stride = 0;
    EXPECT_FALSE(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout));
}

TEST_F(FMeshPSOPrecacheVulkanTests, GBufferCollectionSkipsMissingPermutationsWithoutCollectingDefault)
{
    using namespace Durin; using namespace RendererPrivate;
    auto& Renderer = Rendering->GetRenderer();
    Durin::Testing::FEngineTestEnvironment EngineEnv;
    ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    TStrongObjectPtr<DMaterial> ForwardOnly(NewObject<DMaterial>());
    FMaterialStaticProperties Properties;
    Properties.PassUsage = 1;
    ASSERT_TRUE(ForwardOnly->SetStaticProperties(Properties));
    ForwardOnly->CacheResourceShadersForRendering(Level);
    FAssetCompilingManager::Get().FinishCompilationForObject(*ForwardOnly);
    ASSERT_TRUE(ForwardOnly->GetGameThreadShaderMap());
    auto GBuffer = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
    ASSERT_TRUE(GBuffer);
    for (auto* Material : {DMaterial::GetDefaultMaterial(), ForwardOnly.Get()})
    {
        auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, Level);
        ASSERT_TRUE(Params);
        Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
        Params->PreparationConfig.Settings.bHybrid = true;
        Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
        FPSOPrecacheDataArray Out;
        GBuffer->CollectPSOInitializers(*Params, Out);
        EXPECT_EQ(Out.empty(), Material == ForwardOnly.Get());
    }
}

TEST_F(FMeshPSOPrecacheVulkanTests, DefaultShadowShadersPreserveRequestedTwoSidedRaster)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
    Durin::Testing::FEngineTestEnvironment EngineEnv;
    ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    FMaterialStaticProperties Properties;
    Properties.bTwoSided = true;
    ASSERT_TRUE(Material->SetStaticProperties(Properties));
    Material->CacheResourceShadersForRendering(Level);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
    auto Shadow = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    ASSERT_TRUE(Shadow);
    const auto Collect = [&](DMaterialInterface& Source, FPSOPrecacheDataArray& Out) {
        auto Params = FMaterialPSOPrecacheParams::FromMaterial(Source, Level);
        ASSERT_TRUE(Params);
        Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
        Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
        Shadow->CollectPSOInitializers(*Params, Out);
        ASSERT_EQ(Out.size(), 1u);
    };
    FPSOPrecacheDataArray Default, Requested;
    ASSERT_NO_FATAL_FAILURE(Collect(*DMaterial::GetDefaultMaterial(), Default));
    ASSERT_NO_FATAL_FAILURE(Collect(*Material, Requested));
    const auto& Reference = Default.front().GetGraphicsInitializer();
    const auto& Actual = Requested.front().GetGraphicsInitializer();
    EXPECT_EQ(Actual.BoundShaders.VertexShader, Reference.BoundShaders.VertexShader);
    EXPECT_EQ(Actual.BoundShaders.FragmentShader, Reference.BoundShaders.FragmentShader);
    EXPECT_EQ(Actual.RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
    EXPECT_NE(Reference.RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
}

TEST_F(FMeshPSOPrecacheVulkanTests, RemovingPermutationRejoinsParentWithoutRetiringSharedRequests)
{
    auto& Renderer = Rendering->GetRenderer();
    Durin::Testing::FEngineTestEnvironment EngineEnv;
    ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
    using namespace Durin; using namespace RendererPrivate;
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    const std::array Factories{FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType())};
    TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
    Parent->CacheResourceShadersForRendering(Level);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Parent);
    TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
    FMaterialPropertyOverrides Overrides;
    Overrides.bOverrideTwoSided = true;
    Overrides.Values.bTwoSided = true;
    ASSERT_TRUE(Child->SetParentAndPropertyOverrides(Parent.Get(), Overrides));
    Child->CacheResourceShadersForRendering(Level);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Child);
    auto Precache = [&](DMaterialInterface& Material) {
        std::vector<FMaterialPSOPrecacheRequestID> Requests;
        Material.PrecachePSOs(Level, Factories, {}, EPSOPrecachePriority::High, Requests);
        return Requests.empty() ? FMaterialPSOPrecacheRequestID{} : Requests.front();
    };
    const auto Shared = Precache(*Parent);
    const auto Variant = Precache(*Child);
    ASSERT_TRUE(Shared != 0 && Variant != 0);
    ASSERT_NE(Shared, Variant);
    const auto Retained = FMaterialPSOPrecacheParams::FromMaterial(*Child, Level);
    ASSERT_TRUE(Retained);
    const auto OldMap = Retained->Material->GetGameThreadShaderMap();
    ASSERT_TRUE(OldMap && OldMap->GetCompilationOutput().StaticProperties.bTwoSided);
    ASSERT_TRUE(Child->SetPropertyOverrides({}));
    // A resident hit may already have repopulated the local editor resource.
    EXPECT_NE(Retained->Material->GetGameThreadShaderMap(), OldMap);
    EXPECT_NE(Child->GetMaterialResource(Level), Retained->Material.get());
    ASSERT_EQ(Child->GetMaterialResource(Level), Parent->GetMaterialResource(Level));
    EXPECT_EQ(Precache(*Child), Shared);
}

TEST_F(FMeshPSOPrecacheVulkanTests, ShaderReloadRetiresStaleCoverage)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    Material->CacheResourceShadersForRendering(Level);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, Level);
    ASSERT_TRUE(Params);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
    const auto Config = Renderer.GetSceneRenderPreparationConfig(Level);
    const auto ShaderGeneration = GetShaderReloadGeneration();
    std::vector<Tasks::FTask> Events;
    Params->PreparationConfig = Config;
    const auto Original = FMaterialPSORequestManager::Get().PrecachePSOs(*Params, Events);
    ASSERT_NE(Original, 0u);
    ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ShaderChanged).bSuccess);
    // The request only queues invalidation. Observe the completed render-thread update.
    FlushRenderingCommands();
    EXPECT_GT(GetShaderReloadGeneration(), ShaderGeneration);
    EXPECT_EQ(Renderer.GetSceneRenderPreparationConfig(Level), Config);
    const auto Current = FMaterialPSORequestManager::Get().PrecachePSOs(*Params, Events);
    ASSERT_NE(Current, 0u);
    EXPECT_NE(Current, Original);
}

TEST_F(FMeshPSOPrecacheVulkanTests, HitProxyAloneDoesNotWarmMaterialPSOs)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
    const auto Config = Renderer.GetSceneRenderPreparationConfig(FSceneInterface::GetDefaultFeatureLevel());
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    Material->CacheResourceShadersForRendering(Config.FeatureLevel);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, Config.FeatureLevel);
    ASSERT_TRUE(Params);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
    Params->PreparationConfig = Config;
    Params->PreparationConfig.Settings.bForward = false;
    Params->PreparationConfig.Settings.bHybrid = false;
    Params->PreparationConfig.Settings.bHitProxy = true;
    Params->PrecachePSOParams.Participation = {false, false};

    auto& Manager = FMaterialPSORequestManager::Get();
    std::vector<Tasks::FTask> Events;
    const auto& Map = Params->Material->GetGameThreadShaderMap();
    EXPECT_TRUE(Map->CollectPSOPrecacheData(*Params).empty());
    const auto Empty = Manager.PrecachePSOs(*Params, Events);
    Params->PrecachePSOParams.Participation.bRenderInMainPass = true;
    EXPECT_TRUE(Map->CollectPSOPrecacheData(*Params).empty());
    const auto HitProxy = Manager.PrecachePSOs(*Params, Events);
    ASSERT_TRUE(Empty != 0 && HitProxy != 0);
    EXPECT_TRUE(Events.empty());
    EnqueueRenderCommand("ReleaseEmptyRequests", [&](FRHICommandListImmediate&) { Manager.Invalidate(); });
    FlushRenderingCommands();
}

TEST_F(FMeshPSOPrecacheVulkanTests, CollectedInitializersCoverDrawStatesParticipationAndRequiredRoutes)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
	std::unique_ptr<FMeshPassProcessor> ReusableCollector;
    const auto Factory = FStaticMeshBatchBinding::StaticType();
    const FPSOPrecacheVertexFactoryData VertexFactory(Factory);
    const auto InitialConfig = Renderer.GetSceneRenderPreparationConfig(FSceneInterface::GetDefaultFeatureLevel());
    for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
    for (const auto Shading : {EMaterialShadingModel::DefaultLit, EMaterialShadingModel::Unlit, EMaterialShadingModel::ClearCoat})
    {
        if (Shading == EMaterialShadingModel::ClearCoat && Blend == EMaterialBlendMode::Translucent) continue;
        SCOPED_TRACE(std::format("blend={} shading={}", uint8(Blend), uint8(Shading)));
        TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
        FMaterialStaticProperties Properties; Properties.BlendMode = Blend; Properties.ShadingModel = Shading;
        ASSERT_TRUE(Material->SetStaticProperties(Properties));
        TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(NewObject<DMaterialExpressionScalarParameter>());
        Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = "CollectorScalar"}; Parameter->DefaultValue = 0.5f;
        FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Parameter.Get()};
        const std::array<DMaterialExpression*, 1> Expressions{Parameter.Get()};
        ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
        Material->CacheResourceShadersForRendering(InitialConfig.FeatureLevel);
        FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
        TStrongObjectPtr<DMaterialInstanceConstant> TwoSided(NewObject<DMaterialInstanceConstant>());
        FMaterialPropertyOverrides Overrides;
        Overrides.bOverrideTwoSided = true;
        Overrides.Values.bTwoSided = true;
        ASSERT_TRUE(TwoSided->SetParentAndPropertyOverrides(Material.Get(), Overrides));
        TwoSided->CacheResourceShadersForRendering(InitialConfig.FeatureLevel);
        FAssetCompilingManager::Get().FinishCompilationForObject(*TwoSided);
        const auto DoubleSided = FMaterialPSOPrecacheParams::FromMaterial(*TwoSided, InitialConfig.FeatureLevel);
        ASSERT_TRUE(DoubleSided);
        ASSERT_TRUE(DoubleSided->Material->IsTwoSided());
        struct FCase {
            EMeshPipelinePass Pass;
            FSceneRenderPreparationConfig Config;
            FPSOPrecacheParams Params;
            uint8 Scenario;
            std::unique_ptr<FMeshPassProcessor> Processor;
            FPSOPrecacheDataArray Initializers;
        };
        std::vector<FCase> Cases;
        auto Captured = FMaterialPSOPrecacheParams::FromMaterial(*Material, InitialConfig.FeatureLevel);
        ASSERT_TRUE(Captured);
        TStrongObjectPtr<DMaterialInstanceConstant> NoDepth(NewObject<DMaterialInstanceConstant>());
        FMaterialPropertyOverrides Depth;
        Depth.bOverrideDepthWritePolicy = true;
        Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
        ASSERT_TRUE(NoDepth->SetParentAndPropertyOverrides(Material.Get(), Depth));
        const auto DepthOverride = FMaterialPSOPrecacheParams::FromMaterial(*NoDepth, InitialConfig.FeatureLevel);
        ASSERT_TRUE(DepthOverride);
        ASSERT_NE(DepthOverride->Material, Captured->Material);
        ASSERT_EQ(DepthOverride->Material->GetGameThreadShaderMap(), Captured->Material->GetGameThreadShaderMap());
        auto& AggregateParams = *Captured;
        AggregateParams.VertexFactoryData = VertexFactory;
        AggregateParams.Priority = EPSOPrecachePriority::High; AggregateParams.FeatureLevel = InitialConfig.FeatureLevel;
        AggregateParams.PreparationConfig = InitialConfig;
        // Full raster/topology matrix plus focused participation/configuration cases.
        for (uint8 Scenario = 0; Scenario < 17; ++Scenario)
        for (size_t PassIndex = 0; PassIndex < MeshPassSlotCount; ++PassIndex)
        {
            const auto Pass = static_cast<EMeshPipelinePass>(PassIndex);
            if (FPassProcessorManager::GetPassFlags(EShadingPath::Deferred, Pass) == EMeshPassFlags::None) continue;
            if (Scenario == 15 && Pass != EMeshPipelinePass::Forward) continue;
            FCase Case{Pass, InitialConfig, {}, Scenario};
            Case.Params.bDisableBackFaceCulling = Scenario < 8 && (Scenario & 2);
            if (Scenario < 8 && (Scenario & 4)) Case.Params.Topology = EGeometryTopology::LineList;
            if (Scenario == 8) Case.Params.Participation.bCastShadow = false;
            if (Scenario == 9) Case.Params.Participation = {true, false};
            if (Scenario == 10) Case.Params.Participation = {false, false};
            if (Scenario == 11) {
                Case.Config.Settings.bHybrid = false;
            }
            if (Scenario == 12) Case.Config.Settings.bForward = false;
            if (Scenario == 13 || Scenario == 14) Case.Params.bReverseCulling = true;
            if (Scenario == 13) Case.Params.bDisableBackFaceCulling = true;
            Case.Initializers.emplace_back(); // Caller-owned prefix must survive collection.
            Cases.push_back(std::move(Case));
        }
        for (auto& Case : Cases) {
            Case.Processor = Case.Scenario == 15 && ReusableCollector ? std::move(ReusableCollector)
                : FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Case.Pass);
            auto Params = AggregateParams;
            if (Case.Scenario < 8 && (Case.Scenario & 1)) Params.Material = DoubleSided->Material;
            if (Case.Scenario == 16) Params.Material = DepthOverride->Material;
            Params.PrecachePSOParams = Case.Params;
            Params.PreparationConfig = Case.Config;
            Params.VertexFactoryData = VertexFactory;
            Case.Processor->CollectPSOInitializers(Params, Case.Initializers);
            FPSOPrecacheDataArray Again(1);
            Case.Processor->CollectPSOInitializers(Params, Again);
            EXPECT_EQ(Again.size(), Case.Initializers.size());
            if (Case.Scenario != 15) continue;
            auto Changed = Params;
            Changed.Material = DoubleSided->Material;
            FPSOPrecacheDataArray Current;
            Case.Processor->CollectPSOInitializers(Changed, Current);
            ASSERT_EQ(Current.size() + 1, Case.Initializers.size());
            for (const auto& Data : Current) EXPECT_EQ(Data.GetGraphicsInitializer().RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
            EXPECT_EQ(std::ranges::count_if(Current, [&](const auto& Data) {
                return Data.bRequired && Data.GetGraphicsInitializer().DepthStencilState->GetInitializer().CompareOp
                    == ERHIDepthCompareOp::GreaterOrEqual;
            }), 1);
        }
#if PSO_PRECACHING_VALIDATE
        PSOPrecacheValidation::SetEnabled(true);
        struct FCleanup { ~FCleanup() { PSOPrecacheValidation::SetEnabled(false); } } Cleanup;
#endif
        const auto Aggregate = AggregateParams.Material->GetGameThreadShaderMap()->CollectPSOPrecacheData(AggregateParams);
        for (const auto& Case : Cases) {
            SCOPED_TRACE(std::format("pass={} topology={} main={} shadow={}", uint8(Case.Pass), uint8(Case.Params.Topology),
                Case.Params.Participation.bRenderInMainPass, Case.Params.Participation.bCastShadow));
            const bool Main = Case.Params.Participation.bRenderInMainPass;
            bool Applicable = false;
            switch (Case.Pass) {
            case EMeshPipelinePass::Forward: Applicable = Main && Case.Config.Settings.bForward; break;
            case EMeshPipelinePass::SortedTranslucency: Applicable = Main && Case.Config.Settings.bHybrid && Blend == EMaterialBlendMode::Translucent; break;
            case EMeshPipelinePass::ShadowDepth: Applicable = Case.Params.Participation.bCastShadow && Blend != EMaterialBlendMode::Translucent; break;
            case EMeshPipelinePass::GBuffer: Applicable = Case.Params.Participation.bRenderInMainPass && Case.Config.Settings.bHybrid && Blend != EMaterialBlendMode::Translucent; break;
            case EMeshPipelinePass::HitProxy: break;
            }
            ASSERT_FALSE(Case.Initializers.front().IsValid());
            if (!Applicable) { EXPECT_EQ(Case.Initializers.size(), 1u); continue; }
            ASSERT_EQ(Case.Initializers.size(), 2u);
            const bool Shadow = Case.Pass == EMeshPipelinePass::ShadowDepth;
            const bool TwoSidedDraw = Case.Params.bDisableBackFaceCulling || (Case.Scenario < 8 && (Case.Scenario & 1));
            const auto& Data = Case.Initializers.back();
            ASSERT_TRUE(Data.IsValid());
#if PSO_PRECACHING_VALIDATE
            EXPECT_EQ(Data.PSOCollectorIndex, Case.Processor->PSOCollectorIndex);
            EXPECT_EQ(Data.VertexFactoryType, Factory);
#endif
            EXPECT_EQ(Data.Priority, EPSOPrecachePriority::Medium);
            const auto& PSO = Data.GetGraphicsInitializer();
            const auto& Raster = PSO.RasterizerState->GetInitializer();
            const auto& Depth = PSO.DepthStencilState->GetInitializer();
            EXPECT_EQ(Raster.PolygonMode, ERHIPolygonMode::Fill);
            EXPECT_EQ(Raster.FrontFace, Case.Params.bReverseCulling ? ERHIFrontFace::CounterClockwise : ERHIFrontFace::Clockwise);
            EXPECT_EQ(PSO.PrimitiveTopology, Case.Params.Topology);
            EXPECT_EQ(Raster.CullMode, TwoSidedDraw ? ERHICullMode::None : ERHICullMode::Back);
            EXPECT_EQ(Raster.bEnableDepthBias, Shadow);
            EXPECT_EQ(Raster.DepthBiasConstantFactor, 0.f);
            EXPECT_EQ(Raster.DepthBiasSlopeFactor, 0.f);
            EXPECT_EQ(Raster.DepthBiasClamp, 0.f);
            EXPECT_TRUE(Data.bRequired);
            EXPECT_EQ(Depth.CompareOp, Shadow ? ERHIDepthCompareOp::Less : ERHIDepthCompareOp::DepthNearOrEqual);
            EXPECT_EQ(Depth.bEnableWrite, Shadow || Case.Pass == EMeshPipelinePass::GBuffer
                || (Blend != EMaterialBlendMode::Translucent && Case.Scenario != 16));
            EXPECT_EQ(PSO.RenderTargetLayout.NumColorRenderTargets,
                Shadow ? 0u : Case.Pass == EMeshPipelinePass::GBuffer ? 5u : 1u);
            EXPECT_EQ(PSO.BlendState->GetInitializer()[0].bEnable,
                Blend == EMaterialBlendMode::Translucent);
        }
        for (auto& Case : Cases) if (Case.Scenario == 15) ReusableCollector = std::move(Case.Processor);
        std::vector<std::pair<FGraphicsPipelineStateKey, bool>> Expected;
        for (const auto& Case : Cases) {
            if (Case.Scenario != 0 || Case.Initializers.size() == 1) continue;
            const auto& Data = Case.Initializers.back();
            const auto Key = BuildGraphicsPipelineStateKey(Data.GetGraphicsInitializer(), GDynamicRHI->RHIGetCapabilities());
            ASSERT_TRUE(Key); Expected.emplace_back(*Key, Data.bRequired);
        }
        ASSERT_EQ(Aggregate.size(), Expected.size());
        for (const auto& Data : Aggregate) {
            ASSERT_EQ(Data.GetType(), FPSOPrecacheData::EType::Graphics);
            const auto Key = BuildGraphicsPipelineStateKey(Data.GetGraphicsInitializer(), GDynamicRHI->RHIGetCapabilities());
            ASSERT_TRUE(Key); EXPECT_EQ(Data.Priority, EPSOPrecachePriority::Medium);
#if PSO_PRECACHING_VALIDATE
            EXPECT_NE(Data.PSOCollectorIndex, INDEX_NONE);
            PSOPrecacheValidation::Clear();
#endif
            const auto Request = PrecachePSO(Data);
            ASSERT_EQ(Request.Wait(), ERHIPipelineState::Ready);
#if PSO_PRECACHING_VALIDATE
            EXPECT_EQ(PSOPrecacheValidation::Check(Data.GetGraphicsInitializer(), Data.PSOCollectorIndex, Data.VertexFactoryType).Result,
                PSOPrecacheValidation::EResult::Hit);
            auto DifferentState = Data.GetGraphicsInitializer();
            {
                auto StateDesc = DifferentState.DepthStencilState->GetInitializer();
                StateDesc.bEnableWrite = !StateDesc.bEnableWrite;
                DifferentState.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
            }
            EXPECT_NE(PSOPrecacheValidation::Check(DifferentState, Data.PSOCollectorIndex, Data.VertexFactoryType).Result,
                PSOPrecacheValidation::EResult::Hit);
            // Without command debug data only the collected identity supplies provenance.
            const auto Covered = PSOPrecacheValidation::RecordUse(Data.GetGraphicsInitializer(), INDEX_NONE, nullptr);
            EXPECT_EQ(Covered.Result, PSOPrecacheValidation::EResult::Hit);
            EXPECT_EQ(Covered.PSOCollectorIndex, Data.PSOCollectorIndex);
            EXPECT_EQ(Covered.VertexFactoryType, Data.VertexFactoryType);
            EXPECT_EQ(PSOPrecacheValidation::RecordUse(DifferentState, INDEX_NONE, nullptr).Result,
                PSOPrecacheValidation::EResult::Untracked);
#endif
            const auto Found = std::ranges::find(Expected, std::pair{*Key, Data.bRequired});
            ASSERT_NE(Found, Expected.end()); Expected.erase(Found);
        }
        EXPECT_TRUE(Expected.empty());
    }
}
