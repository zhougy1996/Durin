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
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/SceneInterface.h"

#include <gtest/gtest.h>

namespace
{
    template<uint32 Missing>
    class TLimitedVertexShader final : public Durin::RendererPrivate::FStaticMeshVertexShader
    {
    public:
        using Durin::RendererPrivate::FStaticMeshVertexShader::FStaticMeshVertexShader;
        static auto GetFactory() -> const Durin::FVertexFactoryType*
        {
            using namespace Durin; using namespace RendererPrivate;
            static const auto Base = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
            static const FVertexFactoryType Type(
                Missing == MaterialMeshPassShadow ? "PrecacheWithoutShadow" :
                Missing == MaterialMeshPassForward ? "PrecacheWithoutForward" : "PrecacheWithoutGBuffer",
                Base->GetType().GetFlags(), &FLocalVertexFactory::GetPSOPrecacheVertexFetchElements,
                Base->GetType().GetShaderDescription());
            return &Type;
        }
        static auto GetMaterialCompilationDescription() -> Durin::FMaterialShaderEntryDescriptor
        {
            using namespace Durin::RendererPrivate;
            auto D = FStaticMeshVertexShader::GetMaterialCompilationDescription();
            D.VertexFactory = GetFactory;
            D.PassUsage = Missing == MaterialMeshPassForward ? 2 | 4 : 15 & ~(1u << Missing);
            return D;
        }
        static auto StaticType() -> Durin::FMeshMaterialShaderType&
        {
            using namespace Durin; using namespace RendererPrivate;
            static auto Type = MakeMeshMaterialShaderType<TLimitedVertexShader>(
                Missing == MaterialMeshPassShadow ? "FPrecacheWithoutShadowVertexShader" :
                Missing == MaterialMeshPassForward ? "FPrecacheWithoutForwardVertexShader" : "FPrecacheWithoutGBufferVertexShader",
                "/Engine/StaticMeshBasePass", EShaderFrequency::Vertex, "VertexMain", GetParametersMetadata());
            return Type;
        }
    };
    template<uint32 Missing>
    class TLimitedPrecacheFactory final : public Durin::RendererPrivate::FMeshVertexFactoryImplementation
    {
    public:
        auto GetType() const -> const Durin::FVertexFactoryType& override { return *TLimitedVertexShader<Missing>::GetFactory(); }
        auto GetLayoutKey() const -> Durin::FXxHash64 override { return Durin::FStaticMeshBatchBinding{}.GetLayoutKey(); }
        auto GetShaderType(uint32 Pass) const -> Durin::FShaderType* override
        {
            if (Pass == Missing || Pass > Durin::RendererPrivate::MaterialMeshPassShadow) return nullptr;
            return &TLimitedVertexShader<Missing>::StaticType();
        }
    };
    std::atomic<int32> DeferredProbeCalls = 0, MobileProbeCalls = 0;
    class FIndependentProbeCollector final : public Durin::IPSOCollector
    {
        bool Mobile;
        Durin::FShaderRHIRef Shader = Durin::MakeRefCount<Durin::FRHIShader>(Durin::FRHIShaderDesc(Durin::EShaderFrequency::Compute, {}));
    public:
        explicit FIndependentProbeCollector(bool InMobile)
            : IPSOCollector(Durin::FPSOCollectorCreateManager::GetIndex(InMobile ? Durin::EShadingPath::Mobile : Durin::EShadingPath::Deferred,
                "IndependentCollectionProbe")), Mobile(InMobile) {}
        auto CollectPSOInitializers(const Durin::FMaterialPSOPrecacheParams&,
            Durin::FPSOPrecacheDataArray& Out) -> Durin::FPSOCollectorResult override
        {
            ++(Mobile ? MobileProbeCalls : DeferredProbeCalls);
            // Metadata-only compute descriptions exercise generic collector grouping;
            // this explicit collection fixture does not submit them to the driver.
            Durin::FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader.GetReference();
            Out.emplace_back(Initializer, false, Durin::EPSOPrecachePriority::High);
            Out.emplace_back(Initializer, true, Durin::EPSOPrecachePriority::High);
            return {};
        }
    };
    auto CreateDeferredCollectionProbe(Durin::ERHIFeatureLevel) -> std::unique_ptr<Durin::IPSOCollector>
    { return std::make_unique<FIndependentProbeCollector>(false); }
    auto CreateMobileCollectionProbe(Durin::ERHIFeatureLevel) -> std::unique_ptr<Durin::IPSOCollector>
    { return std::make_unique<FIndependentProbeCollector>(true); }
    const Durin::FVertexFactoryType IndependentFactory("IndependentPrecacheOnly",
        Durin::EVertexFactoryFlags::SupportsPSOPrecaching, &Durin::FLocalVertexFactory::GetPSOPrecacheVertexFetchElements);
    const auto LimitedFactories = [] {
        using namespace Durin; using namespace RendererPrivate;
        // Register each shader type before the material compiler enumerates its partitions.
        TLimitedVertexShader<MaterialMeshPassShadow>::StaticType();
        TLimitedVertexShader<MaterialMeshPassForward>::StaticType();
        TLimitedVertexShader<MaterialMeshPassGBuffer>::StaticType();
        std::array<std::shared_ptr<const FMeshVertexFactoryImplementation>, 3> Factories{
            std::make_shared<TLimitedPrecacheFactory<MaterialMeshPassShadow>>(),
            std::make_shared<TLimitedPrecacheFactory<MaterialMeshPassForward>>(),
            std::make_shared<TLimitedPrecacheFactory<MaterialMeshPassGBuffer>>()};
        for (const auto& Factory : Factories) require(RegisterMeshVertexFactory(Factory));
        return Factories;
    }();
}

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

        void PrepareCachedPass(Durin::DMaterial& Material, Durin::FMaterialPSOPrecacheParams& Params,
            Durin::FPSOPrecacheData& Pass)
        {
            using namespace Durin; using namespace RendererPrivate;
            auto& Renderer = Rendering->GetRenderer();
            const auto Level = FSceneInterface::GetDefaultFeatureLevel();
            Material.CacheResourceShadersForRendering(Level);
            FAssetCompilingManager::Get().FinishCompilationForObject(Material);
            auto Accepted = FMaterialPSOPrecacheParams::FromMaterial(Material, Level);
            ASSERT_TRUE(Accepted);
            Params = std::move(*Accepted);
            const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
            ASSERT_TRUE(Factory);
            Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
            Params.PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
            FPSOPrecacheDataArray Passes;
            ASSERT_TRUE(CollectPSOPrecacheData(Params, Passes));
            ASSERT_FALSE(Passes.empty());
            Pass = std::move(Passes.front());
            Pass.bRequired = true;
            Pass.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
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
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*DMaterial::GetDefaultMaterial(), Level);
    ASSERT_TRUE(Params);
    Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
    FPSOPrecacheDataArray Items;
    ASSERT_TRUE(CollectPSOPrecacheData(*Params, Items));
    auto Layout = Params->VertexFactoryData.GetVertexElements();
    ASSERT_TRUE(Layout);
    auto Declaration = PipelineStateCache::GetOrCreateVertexDeclaration(*Layout);
    ASSERT_TRUE(Declaration);
    std::unordered_set<int32> Collectors;
    for (auto& Item : Items)
    {
        if (Item.GetType() != FPSOPrecacheData::EType::Graphics) continue;
        Collectors.insert(Item.PSOCollectorIndex);
        EXPECT_EQ(Item.GetGraphicsInitializer().VertexDeclaration, Declaration.GetReference());
        Item.SetGraphicsInitializer(Item.GetGraphicsInitializer());
        EXPECT_EQ(Item.GetGraphicsInitializer().VertexDeclaration, Declaration.GetReference());
        EXPECT_TRUE(Item.IsValid());
    }
    EXPECT_GT(Collectors.size(), 1u);
    Layout->back().Offset = 1;
    EXPECT_EQ(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout), Declaration);
    (*Layout)[0].Stride += 4;
    EXPECT_NE(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout), Declaration);
    (*Layout)[0].Stride = 0;
    EXPECT_FALSE(PipelineStateCache::GetOrCreateVertexDeclaration(*Layout));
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
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    auto Shadow = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    ASSERT_TRUE(Shadow);
    const auto Collect = [&](DMaterialInterface& Source, FPSOPrecacheDataArray& Out) {
        auto Params = FMaterialPSOPrecacheParams::FromMaterial(Source, Level);
        ASSERT_TRUE(Params);
        Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
        Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
        const auto Result = Shadow->CollectPSOInitializers(*Params, Out);
        ASSERT_TRUE(Result) << Result.error();
        ASSERT_EQ(Out.size(), 2u);
    };
    FPSOPrecacheDataArray Default, Requested;
    ASSERT_NO_FATAL_FAILURE(Collect(*DMaterial::GetDefaultMaterial(), Default));
    ASSERT_NO_FATAL_FAILURE(Collect(*Material, Requested));
    for (size_t Index = 0; Index < Requested.size(); ++Index)
    {
        const auto& Reference = Default[Index].GetGraphicsInitializer();
        const auto& Actual = Requested[Index].GetGraphicsInitializer();
        EXPECT_EQ(Actual.BoundShaders.VertexShader, Reference.BoundShaders.VertexShader);
        EXPECT_EQ(Actual.BoundShaders.FragmentShader, Reference.BoundShaders.FragmentShader);
        EXPECT_EQ(Actual.RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
        EXPECT_NE(Reference.RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
    }
}

TEST_F(FMeshPSOPrecacheVulkanTests, RemovingPermutationRejoinsParentWithoutRetiringSharedRequests)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
    const auto Level = FSceneInterface::GetDefaultFeatureLevel();
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    const std::array Factories{FPSOPrecacheVertexFactoryData(&Factory->GetType())};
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
        std::vector<FMaterialPSOPrecacheRequest> Requests;
        const auto Result = Material.PrecachePSOs(Renderer, Level, Factories, {}, EPSOPrecachePriority::High, Requests);
        EXPECT_TRUE(Result) << Result.error();
        return Requests.empty() ? FMaterialPSOPrecacheRequest{} : Requests.front();
    };
    const auto Shared = Precache(*Parent);
    const auto Variant = Precache(*Child);
    ASSERT_TRUE(Shared.IsValid() && Variant.IsValid());
    ASSERT_NE(Shared.GetValue(), Variant.GetValue());
    const auto Retained = FMaterialPSOPrecacheParams::FromMaterial(*Child, Level);
    ASSERT_TRUE(Retained);
    const auto OldMap = Retained->Material->GetGameThreadShaderMap();
    ASSERT_TRUE(OldMap && OldMap->GetCompilationOutput().StaticProperties.bTwoSided);
    ASSERT_TRUE(Child->SetPropertyOverrides({}));
    // A resident hit may already have repopulated the local editor resource.
    EXPECT_NE(Retained->Material->GetGameThreadShaderMap(), OldMap);
    EXPECT_NE(Child->GetMaterialResource(Level), Retained->Material.get());
    EXPECT_EQ(Variant.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    EXPECT_TRUE(Shared.IsCurrent());
    ASSERT_EQ(Child->GetMaterialResource(Level), Parent->GetMaterialResource(Level));
    EXPECT_EQ(Precache(*Child).GetValue(), Shared.GetValue());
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
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
    const auto Config = Renderer.GetSceneRenderPreparationConfig(Level);
    const auto ShaderGeneration = GetShaderReloadGeneration();
    const auto Original = Renderer.PrecacheMaterialPSOs(*Params);
    ASSERT_GT(Original.GetProgress().Pipelines, 0u) << Original.GetDiagnostic();
    ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ShaderChanged).bSuccess);
    // The request only queues invalidation. Observe the completed render-thread update.
    FlushRenderingCommands();
    EXPECT_GT(GetShaderReloadGeneration(), ShaderGeneration);
    EXPECT_EQ(Renderer.GetSceneRenderPreparationConfig(Level), Config);
    EXPECT_EQ(Original.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    const auto Current = Renderer.PrecacheMaterialPSOs(*Params);
    EXPECT_NE(Current.GetValue(), Original.GetValue());
    EXPECT_GT(Current.GetProgress().Pipelines, 0u) << Current.GetDiagnostic();
}

TEST_F(FMeshPSOPrecacheVulkanTests, EmptyAndOptionalOnlyBatchesAreCollectedOnceBeforeSubmission)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
    const auto Config = Renderer.GetSceneRenderPreparationConfig(FSceneInterface::GetDefaultFeatureLevel());
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    Material->CacheResourceShadersForRendering(Config.FeatureLevel);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, Config.FeatureLevel);
    ASSERT_TRUE(Params);
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
    Params->PreparationConfig = Config;
    Params->PreparationConfig.Settings.bForward = false;
    Params->PreparationConfig.Settings.bHybrid = false;
    Params->PreparationConfig.Settings.bHitProxy = true;
    Params->PrecachePSOParams.Participation = {false, false};

    auto& Manager = FMaterialPSORequestManager::Get();
    uint32 Collections = 0;
    auto Collect = [&](const auto& Input, auto& Items) {
        auto Result = CollectPSOPrecacheData(Input, Items);
        ++Collections;
        EXPECT_EQ(Items.size(), Input.PrecachePSOParams.Participation.bRenderInMainPass ? 2u : 0u);
        for (const auto& Item : Items) {
            EXPECT_FALSE(Item.bRequired);
            EXPECT_EQ(Item.GetType(), FPSOPrecacheData::EType::Graphics);
        }
        return Result;
    };
    const auto Empty = Manager.PrecachePSOs(*Params, Collect);
    Params->PrecachePSOParams.Participation.bRenderInMainPass = true;
    const auto HitProxy = Manager.PrecachePSOs(*Params, Collect);
    ASSERT_TRUE(Empty.IsValid() && HitProxy.IsValid());
    EXPECT_EQ(Empty.GetProgress().State, EMaterialPSOPrecacheState::Ready) << Empty.GetDiagnostic();
    EXPECT_TRUE(Empty.GetProgress().bRequiredReady);
    EXPECT_EQ(Empty.GetProgress().Pipelines, 0u);
    EXPECT_EQ(HitProxy.GetProgress().State, EMaterialPSOPrecacheState::Ready) << HitProxy.GetDiagnostic();
    EXPECT_EQ(HitProxy.GetProgress().Pipelines, 2u);
    EXPECT_EQ(Collections, 2u);
    EnqueueRenderCommand("ReleaseOptionalHitProxy", [&](FRHICommandListImmediate&) { Manager.Invalidate(); });
    FlushRenderingCommands();
}

TEST_F(FMeshPSOPrecacheVulkanTests, MaterialReplacementReleasesRetainedPassBeforeNotification)
{
    using namespace Durin;
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    FMaterialPSOPrecacheParams Params;
    FPSOPrecacheData Pass;
    ASSERT_NO_FATAL_FAILURE(PrepareCachedPass(*Material, Params, Pass));
    const auto Probe = PrecachePSO(Pass);
    ASSERT_TRUE(Probe);
    auto& Manager = FMaterialPSORequestManager::Get();
    const auto ID = Probe.RequestID;
    uint32 Collections = 0;
    auto Collect = [&](const auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pass, Pass};
        return {};
    };
    const auto Owned = Manager.PrecachePSOs(Params, Collect);
    ASSERT_TRUE(Owned.IsValid());
    ASSERT_EQ(Probe.Wait(), ERHIPipelineState::Ready);
    for (int Repeat = 0; Repeat < 32; ++Repeat)
    {
        const auto SharedRequest = Manager.PrecachePSOs(Params, Collect);
        EXPECT_EQ(SharedRequest.GetValue(), Owned.GetValue());
    }
    EXPECT_EQ(Collections, 1u);
    EXPECT_TRUE(Owned.IsCurrent());
    ASSERT_EQ(PipelineStateCache::GetPrecacheStatus(ID)->RetainCount, 2u);
    bool Notified = false;
    auto Subscription = Owned.Subscribe([&] {
        if (Owned.IsCurrent()) return;
        EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(ID)->RetainCount, 0u);
        Notified = true;
    });
    auto Properties = Material->GetStaticProperties();
    Properties.bTwoSided = !Properties.bTwoSided;
    ASSERT_TRUE(Material->SetStaticProperties(Properties));
    EXPECT_TRUE(Notified);
}

TEST_F(FMeshPSOPrecacheVulkanTests, RendererCloseDrainsCachedGraphicsBeforeDeviceShutdown)
{
    using namespace Durin;
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    FMaterialPSOPrecacheParams Params;
    FPSOPrecacheData Pass;
    ASSERT_NO_FATAL_FAILURE(PrepareCachedPass(*Material, Params, Pass));
    const auto Probe = PrecachePSO(Pass);
    ASSERT_TRUE(Probe);
    auto& Manager = FMaterialPSORequestManager::Get();
    const auto Request = Manager.PrecachePSOs(Params, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items.push_back(Pass);
        return {};
    });
    ASSERT_TRUE(Request.IsCurrent());
    ASSERT_EQ(PipelineStateCache::GetPrecacheStatus(Probe.RequestID)->RetainCount, 1u);
    // No pump or wait before Renderer closes. The fixture still owns the device.
    Rendering->ReleaseRenderer();
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
    EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Probe.RequestID)->RetainCount, 0u);
    EXPECT_EQ(Probe.Wait(), ERHIPipelineState::Ready);
}

TEST_F(FMeshPSOPrecacheVulkanTests, CollectedInitializersCoverDrawStatesParticipationAndRequiredRoutes)
{
    auto& Renderer = Rendering->GetRenderer();
    using namespace Durin; using namespace RendererPrivate;
	std::unique_ptr<FMeshPassProcessor> ReusableCollector;
    DeferredProbeCalls = 0; MobileProbeCalls = 0;
    // Temporary contributions are added with no active material sessions and
    // removed after every session has retired. Neither has a draw-pass entry.
    FRegisterPSOCollectorCreateFunction DeferredProbe(&CreateDeferredCollectionProbe, EShadingPath::Deferred, "IndependentCollectionProbe");
    FRegisterPSOCollectorCreateFunction MobileProbe(&CreateMobileCollectionProbe, EShadingPath::Mobile, "IndependentCollectionProbe");
    ASSERT_TRUE(DeferredProbe.IsRegistered() && MobileProbe.IsRegistered());
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey()); ASSERT_TRUE(Factory);
    const FPSOPrecacheVertexFactoryData VertexFactory(&Factory->GetType());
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
            std::shared_ptr<const FMeshVertexFactoryImplementation> Factory;
            uint8 Scenario;
            std::unique_ptr<FMeshPassProcessor> Processor;
            FPSOPrecacheDataArray Initializers;
        };
        std::vector<FCase> Cases;
        FPSOPrecacheDataArray Aggregate, IndependentAggregate;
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
        for (uint8 Scenario = 0; Scenario < 20; ++Scenario)
        for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
        {
            if (Scenario == 18 && Pass != EMeshPipelinePass::Forward) continue;
            FCase Case{Pass, InitialConfig, {}, Scenario < 15 || Scenario >= 18 ? Factory : LimitedFactories[Scenario - 15], Scenario};
            Case.Params.bOrientationChanging = Scenario < 8 && (Scenario & 2);
            if (Scenario < 8 && (Scenario & 4)) Case.Params.Topology = EGeometryTopology::LineList;
            if (Scenario == 8) Case.Params.Participation.bCastShadow = false;
            if (Scenario == 9) Case.Params.Participation = {true, false};
            if (Scenario == 10) Case.Params.Participation = {false, false};
            if (Scenario == 11) {
                Case.Config.Settings.bHybrid = Case.Config.Settings.bHitProxy = Case.Config.bSupportsWireframe = false;
            }
            if (Scenario == 12) Case.Config.Settings.bForward = false;
            if (Scenario == 13) { Case.Params.bWireframe = Case.Config.bSupportsWireframe; Case.Params.bOrientationChanging = true; }
            if (Scenario == 14) Case.Params.bWireframe = Case.Config.bSupportsWireframe;
            Case.Initializers.emplace_back(); // Caller-owned prefix must survive collection.
            Cases.push_back(std::move(Case));
        }
        for (auto& Case : Cases) {
            Case.Processor = Case.Scenario == 18 && ReusableCollector ? std::move(ReusableCollector)
                : FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Case.Pass);
            auto Params = AggregateParams;
            if (Case.Scenario < 8 && (Case.Scenario & 1)) Params.Material = DoubleSided->Material;
            if (Case.Scenario == 19) Params.Material = DepthOverride->Material;
            Params.PrecachePSOParams = Case.Params;
            Params.PreparationConfig = Case.Config;
            Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&Case.Factory->GetType());
            const auto Result = Case.Processor->CollectPSOInitializers(Params, Case.Initializers);
            ASSERT_TRUE(Result) << Result.error();
            FPSOPrecacheDataArray Again(1);
            ASSERT_TRUE(Case.Processor->CollectPSOInitializers(Params, Again));
            EXPECT_EQ(Again.size(), Case.Initializers.size());
            if (Case.Scenario != 18) continue;
            auto Changed = Params;
            Changed.Material = DoubleSided->Material;
            FPSOPrecacheDataArray Current;
            ASSERT_TRUE(Case.Processor->CollectPSOInitializers(Changed, Current));
            ASSERT_EQ(Current.size() + 1, Case.Initializers.size());
            for (const auto& Data : Current) EXPECT_EQ(Data.GetGraphicsInitializer().RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
            EXPECT_EQ(std::ranges::count_if(Current, [&](const auto& Data) {
                return Data.bRequired && Data.GetGraphicsInitializer().DepthStencilState->GetInitializer().CompareOp
                    == ERHIDepthCompareOp::GreaterOrEqual;
            }), 2);
            Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&LimitedFactories[0]->GetType());
            FPSOPrecacheDataArray NewFactory;
            ASSERT_TRUE(Case.Processor->CollectPSOInitializers(Params, NewFactory));
            ASSERT_FALSE(NewFactory.empty());
            for (const auto& Data : NewFactory) EXPECT_EQ(Data.VertexFactoryType, &LimitedFactories[0]->GetType());
        }
        ASSERT_TRUE(CollectPSOPrecacheData(AggregateParams, Aggregate));
        auto IndependentParams = AggregateParams;
        IndependentParams.VertexFactoryData = FPSOPrecacheVertexFactoryData(&IndependentFactory);
        ASSERT_TRUE(CollectPSOPrecacheData(IndependentParams, IndependentAggregate));
        ASSERT_EQ(IndependentAggregate.size(), 2u);
        for (const auto& Data : IndependentAggregate) {
            EXPECT_EQ(Data.GetType(), FPSOPrecacheData::EType::Compute);
            EXPECT_EQ(Data.PSOCollectorIndex, DeferredProbe.GetIndex());
            EXPECT_EQ(Data.VertexFactoryType, nullptr);
        }
        EXPECT_EQ(std::ranges::count_if(Aggregate, [](const auto& Data) { return Data.bRequired; }),
            Blend == EMaterialBlendMode::Translucent ? 5 : 7);
        for (const auto& Case : Cases) {
            SCOPED_TRACE(std::format("pass={} topology={} main={} shadow={}", uint8(Case.Pass), uint8(Case.Params.Topology),
                Case.Params.Participation.bRenderInMainPass, Case.Params.Participation.bCastShadow));
            SCOPED_TRACE(Case.Factory->GetType().GetName());
            FMaterialStaticProperties Identity; Identity.BlendMode = Blend; Identity.ShadingModel = Shading;
            Identity.bTwoSided = Case.Scenario < 8 && (Case.Scenario & 1);
            if (Case.Scenario == 19) Identity.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
            const bool Main = Case.Params.Participation.bRenderInMainPass && Case.Factory->GetShaderType(MaterialMeshPassForward);
            const bool HasGBuffer = Case.Factory->GetShaderType(MaterialMeshPassGBuffer) != nullptr;
            bool Applicable = false;
            switch (Case.Pass) {
            case EMeshPipelinePass::Forward: Applicable = Main && Case.Config.Settings.bForward; break;
            case EMeshPipelinePass::SortedTranslucency: Applicable = Main && Case.Config.Settings.bHybrid && Blend == EMaterialBlendMode::Translucent; break;
            case EMeshPipelinePass::ShadowDepth: Applicable = Case.Params.Participation.bCastShadow && Blend != EMaterialBlendMode::Translucent && Case.Factory->GetShaderType(MaterialMeshPassShadow); break;
            case EMeshPipelinePass::GBuffer: Applicable = Case.Params.Participation.bRenderInMainPass && Case.Config.Settings.bHybrid && Blend != EMaterialBlendMode::Translucent && HasGBuffer; break;
            case EMeshPipelinePass::HitProxy: Applicable = Main && Case.Config.Settings.bHitProxy; break;
            }
            ASSERT_FALSE(Case.Initializers.front().IsValid());
            if (!Applicable) { EXPECT_EQ(Case.Initializers.size(), 1u); continue; }
            ASSERT_GT(Case.Initializers.size(), 1u);
            const bool SupportsWireframe = Case.Config.bSupportsWireframe && Case.Pass != EMeshPipelinePass::ShadowDepth
                && Case.Pass != EMeshPipelinePass::HitProxy;
            const size_t ExpectedInitializers = SupportsWireframe ? 4u : 2u;
            EXPECT_EQ(Case.Initializers.size() - 1, ExpectedInitializers);
            EXPECT_EQ(std::ranges::count_if(Case.Initializers, [](const auto& Data) { return Data.IsValid() && Data.bRequired; }),
                Case.Pass == EMeshPipelinePass::HitProxy ? 0 : 2);
            for (size_t Index = 1; Index < Case.Initializers.size(); ++Index) {
                EXPECT_TRUE(Case.Initializers[Index].IsValid());
                EXPECT_EQ(Case.Initializers[Index].Priority, EPSOPrecachePriority::Medium);
                if (Case.Pass == EMeshPipelinePass::ShadowDepth) EXPECT_TRUE(Case.Initializers[Index].bRequired);
                if (Case.Pass == EMeshPipelinePass::HitProxy) EXPECT_FALSE(Case.Initializers[Index].bRequired);
            }
            for (uint8 Bits = 0; Bits < 4; ++Bits) {
                const FMeshPipelineRasterOptions Raster{(Bits & 2) != 0, (Bits & 1) != 0,
                    Case.Params.bOrientationChanging};
                if (Raster.bWireframe && !Case.Config.bSupportsWireframe) continue;
                auto State = MakeMeshPipelineState(Identity, Raster);
                const auto Draw = Case.Processor->DescribeMeshDraw(State, Case.Params.Topology, Blend);
                auto Matches = [&](const FPSOPrecacheData& Data) {
                    const auto& PSO = Data.GetGraphicsInitializer();
                    return Data.IsValid() && PSO.PrimitiveTopology == Draw.Topology && PSO.RenderTargetLayout == Draw.RenderTargets
                        && PSO.RasterizerState->GetInitializer() == Draw.Rasterizer && PSO.DepthStencilState->GetInitializer() == Draw.Depth && PSO.BlendState->GetInitializer() == Draw.ColorBlends;
                };
                EXPECT_TRUE(std::ranges::any_of(Case.Initializers, Matches));
                const bool Required = Case.Pass == EMeshPipelinePass::ShadowDepth || (Case.Pass != EMeshPipelinePass::HitProxy
                    && Raster.bWireframe == Case.Params.bWireframe);
                if (Required) EXPECT_TRUE(std::ranges::any_of(Case.Initializers, [&](const auto& Data) { return Data.bRequired && Matches(Data); }));
            }
        }
        for (auto& Case : Cases) if (Case.Scenario == 18) ReusableCollector = std::move(Case.Processor);
        std::vector<std::pair<FGraphicsPipelineStateKey, bool>> Expected;
        for (const auto& Case : Cases) if (Case.Scenario == 0)
            for (size_t Index = 1; Index < Case.Initializers.size(); ++Index) {
                const auto& Data = Case.Initializers[Index];
                const auto Key = BuildGraphicsPipelineStateKey(Data.GetGraphicsInitializer(), GDynamicRHI->RHIGetCapabilities());
                ASSERT_TRUE(Key); Expected.emplace_back(*Key, Data.bRequired);
            }
        ASSERT_EQ(Aggregate.size(), Expected.size() + 2);
        size_t ComputeCount = 0;
        for (const auto& Data : Aggregate) {
            if (Data.GetType() == FPSOPrecacheData::EType::Compute) { EXPECT_TRUE(Data.IsValid()); ++ComputeCount; continue; }
            const auto Key = BuildGraphicsPipelineStateKey(Data.GetGraphicsInitializer(), GDynamicRHI->RHIGetCapabilities());
            ASSERT_TRUE(Key); EXPECT_EQ(Data.Priority, EPSOPrecachePriority::Medium);
#if PSO_PRECACHING_VALIDATE
            PSOPrecacheValidation::SetEnabled(true);
#endif
            auto Description = Data;
            Description.bRequired = true;
            const auto Request = PrecachePSO(Description);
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
            PSOPrecacheValidation::SetEnabled(false);
#endif
            const auto Found = std::ranges::find(Expected, std::pair{*Key, Data.bRequired});
            ASSERT_NE(Found, Expected.end()); Expected.erase(Found);
        }
        EXPECT_TRUE(Expected.empty());
        EXPECT_EQ(ComputeCount, 2u);

    }
    EXPECT_EQ(DeferredProbeCalls.load(), 16);
    EXPECT_EQ(MobileProbeCalls.load(), 0);

}
