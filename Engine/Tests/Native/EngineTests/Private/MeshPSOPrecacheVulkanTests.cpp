#include "NativeRHITestTiming.h"
#include "Materials/MaterialInstance.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Shader/MaterialShader.h"
#include "PSOPrecache.h"
#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "EngineTestSupport.h"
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
#include "VulkanEngineTestSupport.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialProxyTestAccess.h"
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
    class FMeshPSOPrecacheVulkanTests : public testing::Test
    {
    protected:
        Durin::FRendererModule Renderer;
        Durin::FModuleTestHarness Lifecycle{"MeshPSOCollectionContract"};

        void SetUp() override
        {
            using namespace Durin;
            GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
            InitializeDObjectSystem();
            if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
            ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
            ASSERT_TRUE(InitializeAssetRuntime()); ASSERT_TRUE(RefreshAssetRegistry());
            FModuleManager::Get().LoadModule("RenderCore");
            Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext()); ASSERT_NE(GDynamicRHI, nullptr);
            InitRenderingThread();
            Lifecycle.Start(Renderer);
        }
        void TearDown() override
        {
            if (Durin::GDynamicRHI) { Lifecycle.Shutdown(); Durin::ShutdownRenderingThread(); Durin::Testing::ExitTestRHI(); }
        }
    };
}

TEST_F(FMeshPSOPrecacheVulkanTests, DefaultShadowShadersPreserveRequestedTwoSidedRaster)
{
    using namespace Durin; using namespace RendererPrivate;
    ASSERT_TRUE(DMaterial::InitDefaultMaterials());
    struct FDefaultScope { ~FDefaultScope() { DMaterial::ShutdownDefaultMaterials(); } } DefaultScope;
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
        std::vector<FMaterialPSOPrecacheRequestID> Requests;
        const auto Result = Material.PrecachePSOs(Renderer, Level, Factories, {}, EPSOPrecachePriority::High, Requests);
        EXPECT_TRUE(Result) << Result.error();
        return Requests.empty() ? FMaterialPSOPrecacheRequestID{} : Requests.front();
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

TEST_F(FMeshPSOPrecacheVulkanTests, DeviceResetAndShaderReloadRetireCoverageInTheirOwnGenerations)
{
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
    const auto Generation = [&] {
        FRenderResourceGeneration Result;
        EnqueueRenderCommand("ReadPSOGeneration", [&](FRHICommandListImmediate&) {
            Result = Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation;
        });
        FlushRenderingCommands();
        return Result;
    };
    const auto Before = Generation();
    const auto Config = Renderer.GetSceneRenderPreparationConfig(Level);
    const auto Map = Material->GetGameThreadShaderMap(Level);
    const auto ShaderGeneration = GetShaderReloadGeneration();
    const auto Original = Renderer.PrecacheMaterialPSOs(*Params);
    ASSERT_GT(Original.GetProgress().Pipelines, 0u) << Original.GetDiagnostic();
    ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::Device).bSuccess);
    const auto Device = Generation();
    EXPECT_GT(Device.Device, Before.Device);
    EXPECT_EQ(Device.Shader, Before.Shader);
    EXPECT_EQ(GetShaderReloadGeneration(), ShaderGeneration);
    EXPECT_EQ(Material->GetGameThreadShaderMap(Level), Map);
    EXPECT_EQ(Original.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    const auto Replacement = Renderer.PrecacheMaterialPSOs(*Params);
    ASSERT_GT(Replacement.GetProgress().Pipelines, 0u) << Replacement.GetDiagnostic();
    EXPECT_NE(Original.GetValue(), Replacement.GetValue());
    ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ShaderChanged).bSuccess);
    const auto Reload = Generation();
    EXPECT_GT(Reload.Shader, Device.Shader);
    EXPECT_EQ(Reload.Device, Device.Device);
    EXPECT_GT(GetShaderReloadGeneration(), ShaderGeneration);
    EXPECT_EQ(Renderer.GetSceneRenderPreparationConfig(Level), Config);
    EXPECT_EQ(Replacement.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    const auto Current = Renderer.PrecacheMaterialPSOs(*Params);
    EXPECT_NE(Current.GetValue(), Replacement.GetValue());
    EXPECT_GT(Current.GetProgress().Pipelines, 0u) << Current.GetDiagnostic();
}

TEST_F(FMeshPSOPrecacheVulkanTests, EmptyAndOptionalOnlyBatchesAreCollectedOnceBeforeSubmission)
{
    using namespace Durin; using namespace RendererPrivate;
    const auto Config = Renderer.GetSceneRenderPreparationConfig(FSceneInterface::GetDefaultFeatureLevel());
    TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
    Material->CacheResourceShadersForRendering(Config.FeatureLevel);
    FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
    auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, Config.FeatureLevel);
    ASSERT_TRUE(Params);
    // A complete accepted program needs neither a proxy nor an installed RT map.
    Params->Material = FMaterialProxyTestAccess::MakePSOResource(Config.FeatureLevel, Params->Material->GetGameThreadShaderMap());
    const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Factory);
    Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
    Params->PreparationConfig = Config;
    Params->PreparationConfig.Settings.bForward = false;
    Params->PreparationConfig.Settings.bHybrid = false;
    Params->PreparationConfig.Settings.bHitProxy = true;
    Params->PrecachePSOParams.Participation = {false, false};

    FMaterialPSORequestManager Manager;
    uint32 Collections = 0;
    auto Collect = [&](const auto& Input, auto& Items) {
        auto Result = CollectPSOPrecacheData(Input, Items);
        ++Collections;
        EXPECT_EQ(Items.size(), Input.PrecachePSOParams.Participation.bRenderInMainPass ? 4u : 0u);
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
    EXPECT_EQ(HitProxy.GetProgress().Pipelines, 4u);
    EXPECT_EQ(Collections, 2u);
    EnqueueRenderCommand("ReleaseOptionalHitProxy", [&](FRHICommandListImmediate&) { Manager.Close(); });
    FlushRenderingCommands();
}

TEST_F(FMeshPSOPrecacheVulkanTests, CollectedInitializersCoverDrawStatesParticipationAndRequiredRoutes)
{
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
                Case.Params.bReversedZ = true;
            }
            if (Scenario == 12) Case.Config.Settings.bForward = false;
            if (Scenario == 13) { Case.Params.bWireframe = Case.Config.bSupportsWireframe; Case.Params.bReversedZ = true; }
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
            Changed.PrecachePSOParams.bReversedZ = !Case.Params.bReversedZ;
            FPSOPrecacheDataArray Current;
            ASSERT_TRUE(Case.Processor->CollectPSOInitializers(Changed, Current));
            ASSERT_EQ(Current.size() + 1, Case.Initializers.size());
            for (const auto& Data : Current) EXPECT_EQ(Data.GetGraphicsInitializer().RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
            EXPECT_EQ(std::ranges::count_if(Current, [&](const auto& Data) {
                return Data.bRequired && Data.GetGraphicsInitializer().DepthStencilState->GetInitializer().CompareOp
                    == (Changed.PrecachePSOParams.bReversedZ ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::Less);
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
            case EMeshPipelinePass::GBuffer: Applicable = Main && Case.Config.Settings.bHybrid && Blend != EMaterialBlendMode::Translucent && HasGBuffer; break;
            case EMeshPipelinePass::HitProxy: Applicable = Main && Case.Config.Settings.bHitProxy; break;
            }
            ASSERT_FALSE(Case.Initializers.front().IsValid());
            if (!Applicable) { EXPECT_EQ(Case.Initializers.size(), 1u); continue; }
            ASSERT_GT(Case.Initializers.size(), 1u);
            size_t ExpectedInitializers = Case.Pass == EMeshPipelinePass::ShadowDepth ? 2u
                : Case.Pass == EMeshPipelinePass::HitProxy ? 4u : Case.Config.bSupportsWireframe ? 8u : 4u;
            if (Case.Pass == EMeshPipelinePass::GBuffer && Shading != EMaterialShadingModel::ClearCoat) ExpectedInitializers *= 2;
            EXPECT_EQ(Case.Initializers.size() - 1, ExpectedInitializers);
            EXPECT_EQ(std::ranges::count_if(Case.Initializers, [](const auto& Data) { return Data.IsValid() && Data.bRequired; }),
                Case.Pass == EMeshPipelinePass::HitProxy ? 0 : 2);
            for (size_t Index = 1; Index < Case.Initializers.size(); ++Index) {
                EXPECT_TRUE(Case.Initializers[Index].IsValid());
                EXPECT_EQ(Case.Initializers[Index].Priority, EPSOPrecachePriority::Medium);
                if (Case.Pass == EMeshPipelinePass::ShadowDepth) EXPECT_TRUE(Case.Initializers[Index].bRequired);
                if (Case.Pass == EMeshPipelinePass::HitProxy) EXPECT_FALSE(Case.Initializers[Index].bRequired);
            }
            for (uint8 Bits = 0; Bits < 8; ++Bits) {
                const FMeshPipelineRasterOptions Raster{(Bits & 4) != 0, (Bits & 1) != 0,
                    Case.Params.bOrientationChanging, (Bits & 2) != 0};
                if (Raster.bWireframe && !Case.Config.bSupportsWireframe) continue;
                auto State = MakeMeshPipelineState(Identity, Raster);
                State.bGBufferModelData = Case.Pass == EMeshPipelinePass::GBuffer && Shading == EMaterialShadingModel::ClearCoat;
                const auto Draw = Case.Processor->DescribeMeshDraw(State, Case.Params.Topology, Blend, Raster.bReversedZ);
                auto Matches = [&](const FPSOPrecacheData& Data) {
                    const auto& PSO = Data.GetGraphicsInitializer();
                    return Data.IsValid() && PSO.PrimitiveTopology == Draw.Topology && PSO.RenderTargetLayout == Draw.RenderTargets
                        && PSO.RasterizerState->GetInitializer() == Draw.Rasterizer && PSO.DepthStencilState->GetInitializer() == Draw.Depth && PSO.BlendState->GetInitializer() == Draw.ColorBlends;
                };
                EXPECT_TRUE(std::ranges::any_of(Case.Initializers, Matches));
                const bool Required = Case.Pass == EMeshPipelinePass::ShadowDepth || (Case.Pass != EMeshPipelinePass::HitProxy
                    && Raster.bWireframe == Case.Params.bWireframe && Raster.bReversedZ == Case.Params.bReversedZ);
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
            auto Validation = PSOPrecacheValidation::Track(Data);
            ASSERT_TRUE(Validation);
#endif
            const auto Native = PipelineStateCache::PrecacheGraphicsPipelineState(Data.GetGraphicsInitializer(), "ValidationContract");
            ASSERT_TRUE(Native); ASSERT_EQ(Native->Wait(), ERHIPipelineState::Ready);
#if PSO_PRECACHING_VALIDATE
            PSOPrecacheValidation::Observe(Validation, Native->GetStateObservation());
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
