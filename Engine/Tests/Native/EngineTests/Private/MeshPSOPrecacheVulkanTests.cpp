#include "NativeRHITestTiming.h"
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
        // Capability-only PSO fixtures use their own fixed transport contract.
        // Generated VF extensibility is covered by MaterialCompilerTests.
        static auto GetMaterialCompilationDescription() -> std::optional<Durin::FMaterialShaderEntryDescriptor> { return {}; }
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
    class TLimitedVertexBinding final : public Durin::RendererPrivate::FMeshVertexShaderBinding
    {
        Durin::TMaterialShaderRef<TLimitedVertexShader<Missing>> Shader;
    public:
        explicit TLimitedVertexBinding(const Durin::FMaterialShaders& Map) { Map.TryGetShader(Durin::EShaderFrequency::Vertex, Shader); }

        auto GetReflection() const -> const Durin::FShaderReflectionData* override { return Shader ? &Shader.GetReflection() : nullptr; }
        auto GetSurfaceLayout() const -> const Durin::RendererPrivate::FCompiledSurfaceBindingLayout& override
        { return Shader.GetShader()->GetVertexLayout().Surface; }
        // This fixture collects real PSO initializers but never records geometry draws.
        auto Prepare(const Durin::FRHIUniformBufferRange&,
            const Durin::FVertexFactoryBinding&) const -> Durin::RendererPrivate::FMeshDrawShaderBindings override { return {}; }
    };
    // Real registry contributions must precede shader-inventory freeze. These
    // reuse Local fixed geometry source and remove one capability each.
    class FLimitedPrecacheFactory final : public Durin::RendererPrivate::FMeshVertexFactoryImplementation
    {
        std::shared_ptr<const Durin::RendererPrivate::FMeshVertexFactoryImplementation> Base;
        Durin::FVertexFactoryType Type;
        uint32 Missing;
    public:
        FLimitedPrecacheFactory(std::string_view Name, uint32 InMissing)
            : Base(Durin::RendererPrivate::FindMeshVertexFactory(Durin::FStaticMeshBatchBinding{}.GetFactoryKey())),
              Type(Name, Base->GetType().GetFlags(), &Durin::FLocalVertexFactory::GetPSOPrecacheVertexFetchElements), Missing(InMissing) {}
        auto GetType() const -> const Durin::FVertexFactoryType& override { return Type; }
        auto GetLayoutKey() const -> Durin::FXxHash64 override { return Base->GetLayoutKey(); }
        auto GetShaderType(uint32 Pass) const -> Durin::FShaderType* override
        {
            using namespace Durin::RendererPrivate;
            if (Pass == Missing || !Base->GetShaderType(Pass)) return nullptr;
            if (Missing == MaterialMeshPassShadow) return &TLimitedVertexShader<MaterialMeshPassShadow>::StaticType();
            if (Missing == MaterialMeshPassForward) return &TLimitedVertexShader<MaterialMeshPassForward>::StaticType();
            return &TLimitedVertexShader<MaterialMeshPassGBuffer>::StaticType();
        }
        auto Resolve(const Durin::FMaterialShaders& Map, uint32 Pass) const
            -> std::shared_ptr<const Durin::RendererPrivate::FMeshVertexShaderBinding> override
        {
            using namespace Durin::RendererPrivate;
            if (!GetShaderType(Pass)) return {};
            if (Missing == MaterialMeshPassShadow) return std::make_shared<TLimitedVertexBinding<MaterialMeshPassShadow>>(Map);
            if (Missing == MaterialMeshPassForward) return std::make_shared<TLimitedVertexBinding<MaterialMeshPassForward>>(Map);
            return std::make_shared<TLimitedVertexBinding<MaterialMeshPassGBuffer>>(Map);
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
        auto CollectPSOInitializers(const Durin::FSceneRenderPreparationConfig&, const Durin::FMaterialShaderMap&, const Durin::FMaterialStaticProperties&,
            const Durin::FPSOPrecacheVertexFactoryData&, const Durin::FPSOPrecacheParams&, Durin::FPSOPrecacheDataArray& Out) -> void override
        {
            ++(Mobile ? MobileProbeCalls : DeferredProbeCalls);
            // Metadata-only compute descriptions exercise generic collector grouping;
            // this explicit collection fixture does not submit them to the driver.
            Durin::FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader.GetReference();
            Out.emplace_back(Initializer, false, Durin::EPSOPrecachePriority::High);
            Out.emplace_back(Initializer, true, Durin::EPSOPrecachePriority::High);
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
        std::array<std::shared_ptr<const FMeshVertexFactoryImplementation>, 3> Factories{
            std::make_shared<FLimitedPrecacheFactory>("PrecacheWithoutShadow", MaterialMeshPassShadow),
            std::make_shared<FLimitedPrecacheFactory>("PrecacheWithoutForward", MaterialMeshPassForward),
            std::make_shared<FLimitedPrecacheFactory>("PrecacheWithoutGBuffer", MaterialMeshPassGBuffer)};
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

TEST_F(FMeshPSOPrecacheVulkanTests, EmptyAndOptionalOnlyBatchesAreCollectedOnceBeforeSubmission)
{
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

    FMaterialPSORequestManager Manager;
    const auto Empty = Manager.PrecachePSOs(*Params);
    Params->PrecachePSOParams.Participation.bRenderInMainPass = true;
    const auto HitProxy = Manager.PrecachePSOs(*Params);
    ASSERT_TRUE(Empty.IsValid() && HitProxy.IsValid());
    uint32 Collections = 0;
    auto Pump = [&] {
        EnqueueRenderCommand("PumpOptionalHitProxy", [&](FRHICommandListImmediate&) {
            Manager.Pump([&](const auto& Input, auto& Resources, auto& Items) {
                const auto Result = CollectPSOPrecacheData(Input, Resources,
                    Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation, Items);
                if (Result.Status != EPSOCollectorPreparation::Ready) return Result;
                ++Collections;
                EXPECT_EQ(Items.size(), Input.PrecachePSOParams.Participation.bRenderInMainPass ? 4u : 0u);
                for (const auto& Item : Items) {
                    EXPECT_FALSE(Item.bRequired);
                    EXPECT_EQ(Item.GetType(), FPSOPrecacheData::EType::Graphics);
                }
                return Result;
            });
        });
        FlushRenderingCommands();
    };
    Pump();
    EXPECT_EQ(Empty.GetProgress().State, EMaterialPSOPrecacheState::Ready) << Empty.GetDiagnostic();
    EXPECT_TRUE(Empty.GetProgress().bRequiredReady);
    EXPECT_EQ(Empty.GetProgress().Pipelines, 0u);
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (HitProxy.GetProgress().State == EMaterialPSOPrecacheState::Pending && std::chrono::steady_clock::now() < Deadline)
        Pump();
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
	struct FReuseCleanup {
		std::unique_ptr<FMeshPassProcessor>& Collector;
		~FReuseCleanup() { EnqueueRenderCommand("ReleaseReusableCollector", [this](FRHICommandListImmediate&) { Collector.reset(); }); FlushRenderingCommands(); }
	} ReuseCleanup{ReusableCollector};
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
        const auto Resource = Durin::Testing::CaptureMaterialTestState(*Material, InitialConfig.FeatureLevel);
        ASSERT_TRUE(Resource.HasValidGameThreadShaderMap());
        struct FCase {
            EMeshPipelinePass Pass;
            FSceneRenderPreparationConfig Config;
            FPSOPrecacheParams Params;
            Durin::Testing::FMaterialTestState Material;
            std::shared_ptr<const FMeshVertexFactoryImplementation> Factory;
            uint8 Scenario;
            std::unique_ptr<FMeshPassProcessor> Processor;
            FMaterialPSOPrecacheParams RequestParams;
            FPSOPrecacheDataArray Initializers;
            bool Ready = false, Collected = false;
        };
        std::vector<FCase> Cases;
        struct FCollectedBatch {
            std::shared_ptr<FMaterialPSOCollectionResources> Resources;
            FPSOPrecacheDataArray PSOInitializers;
            bool Ready = false;
        };
        FCollectedBatch Aggregate, IndependentAggregate;
        auto Captured = FMaterialPSOPrecacheParams::FromMaterial(*Material, InitialConfig.FeatureLevel);
        ASSERT_TRUE(Captured);
        auto& AggregateParams = *Captured;
        AggregateParams.VertexFactoryData = VertexFactory;
        AggregateParams.Priority = EPSOPrecachePriority::High; AggregateParams.FeatureLevel = InitialConfig.FeatureLevel;
        AggregateParams.PreparationConfig = InitialConfig;
        bool AggregateReady = false;
        struct FReleaseCases {
            std::vector<FCase>& Cases;
            FCollectedBatch& Aggregate;
            FCollectedBatch& IndependentAggregate;
            std::unique_ptr<FMeshPassProcessor>& ReusableCollector;
            ~FReleaseCases() {
                EnqueueRenderCommand("ReleaseMeshPSOCollectionCases", [this](FRHICommandListImmediate&) {
                    for (auto& Case : Cases) if (Case.Scenario == 18) ReusableCollector = std::move(Case.Processor);
                    Cases.clear(); Aggregate = {}; IndependentAggregate = {};
                });
                FlushRenderingCommands();
            }
        } ReleaseCases{Cases, Aggregate, IndependentAggregate, ReusableCollector};
        // Full raster/topology matrix plus focused participation/configuration cases.
        for (uint8 Scenario = 0; Scenario < 19; ++Scenario)
        for (const auto Pass : FPassProcessorManager::GetRegisteredPasses(EShadingPath::Deferred))
        {
            if (Scenario == 18 && Pass != EMeshPipelinePass::Forward) continue;
            FCase Case{Pass, InitialConfig, {}, Resource, Scenario < 15 || Scenario == 18 ? Factory : LimitedFactories[Scenario - 15], Scenario};
            auto P = Properties; P.bTwoSided = Scenario < 8 && (Scenario & 1); Case.Material.StaticProperties = P;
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
        bool Complete = false; std::string Error, Pending;
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        do {
            EnqueueRenderCommand("CollectMeshPSOContract", [&](FRHICommandListImmediate& Commands) {
                ++GRenderFrameCounterRenderThread; Renderer.BeginFrame_RenderThread(Commands);
                const auto DrawCount = Commands.WaitAndGetNumRecordedDrawCommands();
                Complete = true;
                for (auto& Case : Cases) {
                    if (Case.Ready) continue;
                    if (!Case.Processor) {
                        Case.Processor = Case.Scenario == 18 && ReusableCollector ? std::move(ReusableCollector) : FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Case.Pass);
                        auto& Params = Case.RequestParams;
                        Params = AggregateParams;
                        Params.Material.bTwoSided = Case.Material.GetStaticProperties().bTwoSided;
                        Params.PrecachePSOParams = Case.Params; Params.PreparationConfig = Case.Config;
                        Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&Case.Factory->GetType());
                    }
                    auto Params = Case.RequestParams;
                    if (Case.Scenario == 18 && Case.Collected) Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&LimitedFactories[0]->GetType());
                    const auto Ready = Case.Processor->PreparePSOResources(Params,
                        Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation);
                    if (!Ready) { Case.Ready = true; continue; }
                    ASSERT_NE(Ready->Status, EPSOCollectorPreparation::Canceled);
                    if (Ready->Status == EPSOCollectorPreparation::Failed) { Error = Ready->Error; return; }
                    if (Ready->Status == EPSOCollectorPreparation::Pending) {
                        Pending = std::format("scenario={} pass={} factory={}", Case.Scenario, uint8(Case.Pass), Case.Factory->GetType().GetName());
                        Complete = false; continue;
                    }
                    if (Ready->Status == EPSOCollectorPreparation::Ready) {
                        if (Case.Scenario == 18 && Case.Collected) {
                            FPSOPrecacheDataArray NewFactory;
                            Case.Processor->CollectPSOInitializers(Case.Config, *Case.Material.ShaderMap, Case.Material.GetStaticProperties(), Params.VertexFactoryData, Case.Params, NewFactory);
                            ASSERT_FALSE(NewFactory.empty());
                            for (const auto& Data : NewFactory) EXPECT_EQ(Data.VertexFactoryType, &LimitedFactories[0]->GetType());
                        } else {
                            Case.Processor->CollectPSOInitializers(Case.Config, *Case.Material.ShaderMap, Case.Material.GetStaticProperties(), Params.VertexFactoryData, Case.Params, Case.Initializers);
                            FPSOPrecacheDataArray Again(1);
                            Case.Processor->CollectPSOInitializers(Case.Config, *Case.Material.ShaderMap, Case.Material.GetStaticProperties(), Params.VertexFactoryData, Case.Params, Again);
                            EXPECT_EQ(Again.size(), Case.Initializers.size());
                            if (Case.Scenario == 18) {
                                auto Changed = Case.Material;
                                auto Properties = Changed.GetStaticProperties(); Properties.bTwoSided = true; Changed.StaticProperties = Properties;
                                auto ChangedParams = Case.Params; ChangedParams.bReversedZ = !ChangedParams.bReversedZ;
                                FPSOPrecacheDataArray Current;
                                Case.Processor->CollectPSOInitializers(Case.Config, *Changed.ShaderMap, Changed.GetStaticProperties(), Params.VertexFactoryData, ChangedParams, Current);
                                ASSERT_EQ(Current.size() + 1, Case.Initializers.size());
                                for (const auto& Data : Current) EXPECT_EQ(Data.GetGraphicsInitializer().RasterizerState->GetInitializer().CullMode, ERHICullMode::None);
                                EXPECT_EQ(std::ranges::count_if(Current, [&](const auto& Data) {
                                    return Data.bRequired && Data.GetGraphicsInitializer().DepthStencilState->GetInitializer().CompareOp
                                        == (ChangedParams.bReversedZ ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::Less);
                                }), 2);
                                Case.Collected = true; Complete = false; continue;
                            }
                        }
                    }
                    Case.Ready = true;
                }
                auto Collect = [&](auto& Batch, const auto& Input) {
                    if (Batch.Ready) return;
                    const auto Result = CollectPSOPrecacheData(Input, Batch.Resources,
                        Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation, Batch.PSOInitializers);
                    ASSERT_NE(Result.Status, EPSOCollectorPreparation::Canceled);
                    ASSERT_NE(Result.Status, EPSOCollectorPreparation::Failed) << Result.Error;
                    if (Result.Status == EPSOCollectorPreparation::Pending) { Complete = false; return; }
                    Batch.Ready = true;
                };
                Collect(Aggregate, AggregateParams);
                AggregateReady = Aggregate.Ready;
                auto IndependentParams = AggregateParams;
                IndependentParams.VertexFactoryData = FPSOPrecacheVertexFactoryData(&IndependentFactory);
                Collect(IndependentAggregate, IndependentParams);
                if (IndependentAggregate.Ready) EXPECT_EQ(IndependentAggregate.PSOInitializers.size(), 2u);
                for (const auto& Data : IndependentAggregate.PSOInitializers) {
                    EXPECT_EQ(Data.GetType(), FPSOPrecacheData::EType::Compute);
                    EXPECT_EQ(Data.PSOCollectorIndex, DeferredProbe.GetIndex());
                    EXPECT_EQ(Data.VertexFactoryType, nullptr);
                }

                if (Aggregate.Ready)
                    EXPECT_EQ(std::ranges::count_if(Aggregate.PSOInitializers, [](const auto& Data) { return Data.bRequired; }),
                        Blend == EMaterialBlendMode::Translucent ? 5 : 7);
                EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), DrawCount);
            });
            FlushRenderingCommands();
            if (!Error.empty() || Complete) break;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < Deadline);
        ASSERT_TRUE(Error.empty()) << Error; ASSERT_TRUE(Complete) << Pending;
        for (const auto& Case : Cases) {
            SCOPED_TRACE(std::format("pass={} topology={} main={} shadow={}", uint8(Case.Pass), uint8(Case.Params.Topology),
                Case.Params.Participation.bRenderInMainPass, Case.Params.Participation.bCastShadow));
            SCOPED_TRACE(Case.Factory->GetType().GetName());
            FMaterialPlanningPassIdentity Identity; Identity.ShaderMap.BlendMode = Blend; Identity.ShaderMap.ShadingModel = Shading;
            Identity.bTwoSided = Case.Material.GetStaticProperties().bTwoSided;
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
        ASSERT_TRUE(AggregateReady);
        std::vector<std::pair<FGraphicsPipelineStateKey, bool>> Expected;
        for (const auto& Case : Cases) if (Case.Scenario == 0)
            for (size_t Index = 1; Index < Case.Initializers.size(); ++Index) {
                const auto& Data = Case.Initializers[Index];
                const auto Key = BuildGraphicsPipelineStateKey(Data.GetGraphicsInitializer(), GDynamicRHI->RHIGetCapabilities());
                ASSERT_TRUE(Key); Expected.emplace_back(*Key, Data.bRequired);
            }
        ASSERT_EQ(Aggregate.PSOInitializers.size(), Expected.size() + 2);
        size_t ComputeCount = 0;
        for (const auto& Data : Aggregate.PSOInitializers) {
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
