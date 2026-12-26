#include "Materials/MaterialInterface.h"
#if DURIN_WITH_EDITOR
#include "DObject/DObjectGlobals.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/StrongObjectPtr.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#endif
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "DynamicRHI.h"
#include "PipelineStateCache.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	struct FScopedMaterialPSORequests
	{
		FScopedMaterialPSORequests() { FMaterialPSORequestManager::Get().Open(0); }
		~FScopedMaterialPSORequests() { FMaterialPSORequestManager::Get().Close(); }
	};

	class FMaterialPSOTestRHI final : public FDynamicRHI
	{
	public:
		FMaterialPSOTestRHI(const FRHICapabilities& Caps, FRHIPipelineCompileBackend Backend)
		{
			InitializePipelineStateCache(Caps, std::move(Backend));
			Previous = std::exchange(GDynamicRHI, this);
		}
		~FMaterialPSOTestRHI() override { GDynamicRHI = Previous; }
		auto Init(ERHIInitializationMode) -> void override {}
		auto Shutdown() -> void override {}
		auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
		auto RHIEndFrame() -> void override {}
		auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
		auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
		auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override
		{
			ADD_FAILURE();
			return {};
		}
		auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> FComputePipelineStateRHIRef override
		{
			ADD_FAILURE();
			return {};
		}
		auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
		auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> FVertexDeclarationRHIRef override { return {}; }
		auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
		auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
		{
			return {};
		}
		auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> FSamplerRHIRef override { return {}; }
		auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
		auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
		{
			return {};
		}
	private:
		FDynamicRHI* Previous;
	};

	template<class TOwner>
	class TTestPipelines
	{
	public:
		explicit TTestPipelines(bool FailNative = false) : Released(Gate.get_future().share())
		{
			using namespace Durin;
			FRHICapabilities Caps;
			Caps.MaxComputeWorkGroupCount = {65535, 65535, 65535};
			FRHIPipelineCompileBackend Backend{
				.FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
				.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
				.CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
				.CreateCompute = [this, FailNative](const FRHIComputePipelineCreationInputs& Input, const auto&) -> FComputePipelineStateRHIRef {
					if (Input.DebugName == "gated") Released.wait();
					return FailNative ? nullptr : MakeRefCount<FRHIComputePipelineState>();
				},
			};
			Owner = std::make_unique<TOwner>(Caps, std::move(Backend));
			Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		}
		~TTestPipelines()
		{
			Release(); Owner.reset(); Shader = nullptr;
			Durin::RHIFlushDeferredResources();
		}
		auto CancelQueuedRequest() -> Durin::FRHIPipelineStateObservation
		{
			auto Gated = Request(true);
			auto Queued = Request(false);
			auto Closing = std::async(std::launch::async, [this] { Cache().Shutdown(); });
			EXPECT_EQ(Queued.Wait(), Durin::ERHIPipelineState::Canceled);
			Release();
			Closing.get();
			return Queued.Observation;
		}
		auto Release() -> void { if (!GateReleased) { GateReleased = true; Gate.set_value(); } }
		auto TryRequestSlot(uint32 Slot) -> Durin::FPSOPrecacheRequestResult
		{
			using namespace Durin;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, Slot, ERHIBindingType::UniformBuffer);
			auto Result = Cache().PrecacheCompute(Input, "slot");
			if (Result) Descriptions.insert_or_assign(Result.RequestID.Index, FPSOPrecacheData(Input));
			return Result;
		}
		auto Request(bool Gated) -> Durin::FPSOPrecacheRequestResult
		{
			using namespace Durin;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, Gated ? 8u : 4u});
			const auto Result = Cache().PrecacheCompute(Input, Gated ? "gated" : "ready");
			require(Result);
			Descriptions.insert_or_assign(Result.RequestID.Index, FPSOPrecacheData(Input));
			return Result;
		}
		auto Describe(const Durin::FPSOPrecacheRequestResult& Pipeline, bool Required = true)
			-> Durin::FPSOPrecacheData
		{
			auto Data = Descriptions.at(Pipeline.RequestID.Index); Data.bRequired = Required; return Data;
		}
		auto DescribeSlot(uint32 Slot) -> Durin::FPSOPrecacheData
		{
			using namespace Durin;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, Slot, ERHIBindingType::UniformBuffer);
			return FPSOPrecacheData(Input);
		}
		auto Close() -> void { Cache().Shutdown(); }

	private:
		auto Cache() -> FRHIPipelineStateCache&
		{
			if constexpr (std::is_same_v<TOwner, FRHIPipelineStateCache>) return *Owner;
			else return *Owner->RHIGetPipelineStateCache();
		}

		std::unordered_map<size_t, Durin::FPSOPrecacheData> Descriptions;
		std::promise<void> Gate;
		std::shared_future<void> Released;
		bool GateReleased = false;
		std::unique_ptr<TOwner> Owner;
		Durin::FShaderRHIRef Shader;
	};

	using FMaterialPSOTestPipelines = TTestPipelines<FMaterialPSOTestRHI>;
	using FDirectPSOTestPipelines = TTestPipelines<FRHIPipelineStateCache>;

	auto EmptyCollection(const FMaterialPSOPrecacheParams&, FPSOPrecacheDataArray&) -> FPSOCollectorResult
	{
		return {};
	}

	auto StaticMeshFactory() -> const FVertexFactoryType*
	{
		const auto Factory = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
		require(Factory);
		return &Factory->GetType();
	}
}

TEST(FPSOPrecacheTests, MaterialRequestsRequireAnAcceptedProgram)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	auto& Manager = FMaterialPSORequestManager::Get();
	FMaterialPSOPrecacheParams Params;
	Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(StaticMeshFactory());
	EXPECT_FALSE(Manager.PrecachePSOs(Params, EmptyCollection).IsValid());
	Params.Material = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{Params.FeatureLevel});
	EXPECT_FALSE(Manager.PrecachePSOs(Params, EmptyCollection).IsValid());
}

TEST(FPSOPrecacheTests, VertexFactoryPrecacheDescriptionsAreCpuOnlyAndOwnExplicitDefaultLayouts)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	const auto Local = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
	const auto Spline = FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Local);
	ASSERT_TRUE(Spline);
	EXPECT_TRUE(Local->GetType().SupportsPSOPrecaching());
	EXPECT_TRUE(Spline->GetType().SupportsPSOPrecaching());
	EXPECT_FALSE(EnumHasAnyFlags(Local->GetType().GetFlags(), EVertexFactoryFlags::SupportsManualVertexFetch));
	for (const auto Stream : {EVertexInputStreamType::Default, EVertexInputStreamType::PositionOnly, EVertexInputStreamType::PositionAndNormalOnly})
	{
		const auto Elements = FPSOPrecacheVertexFactoryData(&Local->GetType()).GetVertexElements(Stream);
		const auto SplineElements = FPSOPrecacheVertexFactoryData(&Spline->GetType()).GetVertexElements(Stream);
		ASSERT_TRUE(Elements);
		ASSERT_TRUE(SplineElements);
		EXPECT_EQ(*Elements, *SplineElements);
		EXPECT_TRUE(ValidateVertexDeclarationElements(*Elements));
		EXPECT_EQ(std::ranges::count_if(*Elements, [](const auto& Element) { return Element.Type != EVertexElementType::None; }),
			Stream == EVertexInputStreamType::Default ? 8 : Stream == EVertexInputStreamType::PositionOnly ? 1 : 2);
	}
	const auto Fixed = FPSOPrecacheVertexFactoryData(&Local->GetType()).GetVertexElements();
	ASSERT_TRUE(Fixed);
	auto Custom = *Fixed;
	Custom[0].Stride += 4;
	const FPSOPrecacheVertexFactoryData Snapshot(&Local->GetType(), Custom);
	EXPECT_TRUE(Snapshot.MatchesVertexElements(Custom));
	EXPECT_FALSE(Snapshot.MatchesVertexElements(*Fixed));
	Custom[0].Stride += 4;
	EXPECT_FALSE(Snapshot.MatchesVertexElements(Custom));
	const auto Position = Snapshot.GetVertexElements(EVertexInputStreamType::PositionOnly);
	ASSERT_TRUE(Position);
	EXPECT_EQ((*Position)[0], (*Fixed)[0]); // Default overrides do not change reduced streams.
	EXPECT_FALSE(Snapshot.GetVertexElements(EVertexInputStreamType::Count));
	FVertexDeclarationElementList Reused = *Fixed;
	Local->GetType().GetPSOPrecacheVertexFetchElements(EVertexInputStreamType::Count, Reused);
	EXPECT_TRUE(std::ranges::all_of(Reused, [](const auto& Element) { return Element.Type == EVertexElementType::None; }));
}

TEST(FPSOPrecacheTests, VertexFactoryPrecacheRejectsUnsupportedMissingAndMalformedLayouts)
{
	using namespace Durin;
	static const FVertexFactoryType Legacy("PrecacheLegacyFixture");
	static const FVertexFactoryType ExplicitOnly("PrecacheExplicitFixture", EVertexFactoryFlags::SupportsPSOPrecaching);
	static const FVertexFactoryType Manual("PrecacheManualFixture",
		EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsManualVertexFetch,
		+[](EVertexInputStreamType, FVertexDeclarationElementList& Elements) { Elements = {}; });
	EXPECT_EQ(FPSOPrecacheVertexFactoryData{}.GetVertexElements().error(), EPSOPrecacheVertexFactoryError::UnsupportedVertexFactory);
	EXPECT_EQ(FPSOPrecacheVertexFactoryData(&Legacy).GetVertexElements().error(), EPSOPrecacheVertexFactoryError::UnsupportedVertexFactory);
	EXPECT_EQ(FPSOPrecacheVertexFactoryData(&ExplicitOnly).GetVertexElements().error(), EPSOPrecacheVertexFactoryError::MissingVertexElements);
	FVertexDeclarationElementList Elements{};
	Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 16);
	EXPECT_TRUE(FPSOPrecacheVertexFactoryData(&ExplicitOnly, Elements).GetVertexElements());
	EXPECT_EQ(FPSOPrecacheVertexFactoryData(&Legacy, Elements).GetVertexElements().error(), EPSOPrecacheVertexFactoryError::UnsupportedVertexFactory);
	EXPECT_EQ(FPSOPrecacheVertexFactoryData(&ExplicitOnly, Elements).GetVertexElements(EVertexInputStreamType::PositionOnly).error(), EPSOPrecacheVertexFactoryError::UnsupportedStream);
	EXPECT_TRUE(FPSOPrecacheVertexFactoryData(&Manual).GetVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&Manual).GetVertexElements(EVertexInputStreamType::PositionAndNormalOnly));
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&ExplicitOnly, {}).GetVertexElements());
	for (uint32 Mutation = 0; Mutation < 5; ++Mutation)
	{
		SCOPED_TRACE(Mutation);
		auto Invalid = Elements;
		switch (Mutation)
		{
		case 0: Invalid[0].Stride = 4; break;
		case 1: Invalid[1] = FVertexElement(1, 0, EVertexElementType::Float1, 0, 4); break;
		case 2: Invalid[1] = FVertexElement(0, 0, EVertexElementType::Float1, 1, 16); break;
		case 3: Invalid[1] = FVertexElement(0, 12, EVertexElementType::Float1, 1, 20); break;
		case 4: Invalid[2] = FVertexElement(1, 0, EVertexElementType::Float1, 1, 4); break;
		}
		const auto Result = FPSOPrecacheVertexFactoryData(&ExplicitOnly, Invalid).GetVertexElements();
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error(), EPSOPrecacheVertexFactoryError::InvalidVertexElements);
	}
}

TEST(FPSOPrecacheTests, PSOPrecacheDataValidatesSelectedInitializerAndPriority)
{
    using namespace Durin;
    ASSERT_EQ(GDynamicRHI, nullptr);
    auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
    FComputePipelineStateInitializer Input;
    Input.ComputeShader = Shader;
    Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
    FPSOPrecacheData Data(Input);
    Data.bRequired = false;
    EXPECT_EQ(Data.GetType(), FPSOPrecacheData::EType::Compute);
    EXPECT_FALSE(Data.bRequired);
    Data.Priority = EPSOPrecachePriority::Highest;
    EXPECT_TRUE(Data.IsValid());
    Data.SetGraphicsInitializer({});
    EXPECT_FALSE(Data.IsValid());
    Data.SetComputeInitializer({});
    EXPECT_FALSE(Data.IsValid());
    Data.SetComputeInitializer(Input);
    Data.Priority = EPSOPrecachePriority::NotSet;
    EXPECT_FALSE(Data.IsValid());
}

TEST(FPSOPrecacheTests, RejectedMaterialRequestReportsCollectionFailure)
{
    using namespace Durin;
    const auto Request = FMaterialPSOPrecacheRequest::Rejected("failed collection");
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    EXPECT_EQ(Request.GetDiagnostic(), "failed collection");
}

TEST(FPSOPrecacheTests, ShadowPSORequirementsUseTheNormalizedDrawingState)
{
    using namespace Durin;
    using namespace Durin::RendererPrivate;
    FPSOPrecacheParams Params;
    const FMaterialStaticProperties Properties;
    Params.Participation = {true, false};
    Params.bWireframe = true;
    FSceneRenderPreparationConfig Config;
    Config.bSupportsWireframe = false;
    const auto Plan = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth).GetPSOPrecacheVariants(Config, Params);
    ASSERT_EQ(Plan.size(), 2u);
    for (const auto& Entry : Plan) {
        EXPECT_TRUE(Entry.bRequired);
        EXPECT_FALSE(Entry.Raster.bWireframe);
        const auto State = MakeMeshPipelineState(Properties, Entry.Raster);
        const auto Draw = DescribeMeshPipeline(EMeshPipelinePass::ShadowDepth,
            MakeMeshPipelineState(Properties, {true, Entry.Raster.bReverseCulling, false}),
            Params.Topology);
        const auto Precache = DescribeMeshPipeline(EMeshPipelinePass::ShadowDepth, State, Params.Topology);
        EXPECT_EQ(Draw.Rasterizer, Precache.Rasterizer);
        EXPECT_EQ(Draw.Depth, Precache.Depth);
        EXPECT_EQ(Draw.RenderTargets, Precache.RenderTargets);
    }
}

TEST(FPSOPrecacheTests, VertexFactoryRouteEligibilityUsesTheSharedPassFilter)
{
    using namespace Durin;
    using namespace Durin::RendererPrivate;
    const auto Local = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
    ASSERT_TRUE(Local);
    class FLimitedFactory final : public FMeshVertexFactoryImplementation
    {
        const FMeshVertexFactoryImplementation& Base;
        uint32 Unavailable;
    public:
        FLimitedFactory(const FMeshVertexFactoryImplementation& InBase, uint32 InUnavailable)
            : Base(InBase), Unavailable(InUnavailable) {}
        auto GetType() const -> const FVertexFactoryType& override { return Base.GetType(); }
        auto GetLayoutKey() const -> FXxHash64 override { return Base.GetLayoutKey(); }
        auto GetShaderType(uint32 Pass) const -> FShaderType* override
        { return Pass == Unavailable ? nullptr : Base.GetShaderType(Pass); }
    };
    const FLimitedFactory NoShadow(*Local, MaterialMeshPassShadow);
    EXPECT_FALSE(NoShadow.Supports(MaterialMeshPassShadow, {}));
    const auto& Shadow = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    const auto& Forward = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
    const auto& GBuffer = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
    EXPECT_FALSE(Shadow.SupportsVertexFactory(NoShadow));
    EXPECT_TRUE(Forward.SupportsVertexFactory(NoShadow));
    const FLimitedFactory NoReceiver(*Local, MaterialMeshPassForward);
    EXPECT_FALSE(Forward.SupportsVertexFactory(NoReceiver));
    EXPECT_TRUE(GBuffer.SupportsVertexFactory(NoReceiver));
    EXPECT_TRUE(Shadow.SupportsVertexFactory(NoReceiver));
    const FLimitedFactory NoGBuffer(*Local, MaterialMeshPassGBuffer);
    EXPECT_FALSE(GBuffer.SupportsVertexFactory(NoGBuffer));
    EXPECT_TRUE(Forward.SupportsVertexFactory(NoGBuffer));
    EXPECT_FALSE(GBuffer.IsMeshRelevant(FMaterialStaticProperties{}, FPrimitiveRenderParticipation{}, false));
}

namespace
{
    class FRegistryProbeCollector final : public Durin::IPSOCollector
    {
    public:
        Durin::ERHIFeatureLevel FeatureLevel;
        FRegistryProbeCollector(int32 Index, Durin::ERHIFeatureLevel Level) : IPSOCollector(Index), FeatureLevel(Level) {}
        auto CollectPSOInitializers(const Durin::FMaterialPSOPrecacheParams&, Durin::FPSOPrecacheDataArray&)
            -> Durin::FPSOCollectorResult override { return {}; }
    };
    auto CreateDeferredProbe(Durin::ERHIFeatureLevel Level) -> std::unique_ptr<Durin::IPSOCollector>
    { return std::make_unique<FRegistryProbeCollector>(Durin::FPSOCollectorCreateManager::GetIndex(Durin::EShadingPath::Deferred, "RegistryProbe"), Level); }
    auto CreateMobileProbe(Durin::ERHIFeatureLevel Level) -> std::unique_ptr<Durin::IPSOCollector>
    { return std::make_unique<FRegistryProbeCollector>(Durin::FPSOCollectorCreateManager::GetIndex(Durin::EShadingPath::Mobile, "RegistryProbe"), Level); }
}

TEST(FPSOPrecacheTests, CollectorRegistrySeparatesShadingPathsNamesAndIndicesAndRejectsInvalidContributions)
{
    using namespace Durin;
    const auto DeferredCount = FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath::Deferred);
    const auto MobileCount = FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath::Mobile);
    {
        FRegisterPSOCollectorCreateFunction Deferred(&CreateDeferredProbe, EShadingPath::Deferred, "RegistryProbe");
        FRegisterPSOCollectorCreateFunction Mobile(&CreateMobileProbe, EShadingPath::Mobile, "RegistryProbe");
        ASSERT_TRUE(Deferred.IsRegistered()); ASSERT_TRUE(Mobile.IsRegistered());
        EXPECT_EQ(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "RegistryProbe"), Deferred.GetIndex());
        EXPECT_EQ(FPSOCollectorCreateManager::GetIndex(EShadingPath::Mobile, "RegistryProbe"), Mobile.GetIndex());
        EXPECT_EQ(FPSOCollectorCreateManager::GetName(EShadingPath::Deferred, Deferred.GetIndex()), "RegistryProbe");
        EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Mobile, Mobile.GetIndex()), &CreateMobileProbe);
        {
            FRegisterPSOCollectorCreateFunction Duplicate(&CreateMobileProbe, EShadingPath::Deferred, "RegistryProbe");
            EXPECT_FALSE(Duplicate.IsRegistered());
        }
        EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Deferred, Deferred.GetIndex()), &CreateDeferredProbe);
        FRegisterPSOCollectorCreateFunction Null(nullptr, EShadingPath::Deferred, "NullCollector");
        FRegisterPSOCollectorCreateFunction Empty(&CreateMobileProbe, EShadingPath::Mobile, "");
        FRegisterPSOCollectorCreateFunction Invalid(&CreateMobileProbe, EShadingPath::Num, "InvalidCollector");
        EXPECT_FALSE(Null.IsRegistered()); EXPECT_FALSE(Empty.IsRegistered()); EXPECT_FALSE(Invalid.IsRegistered());
        EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Num, 0), nullptr);
        EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Deferred, -1), nullptr);
        EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Deferred, FPSOCollectorCreateManager::MaxPSOCollectorCount), nullptr);
    }
    EXPECT_EQ(FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath::Deferred), DeferredCount);
    EXPECT_EQ(FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath::Mobile), MobileCount);
    EXPECT_EQ(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "RegistryProbe"), -1);
}

TEST(FPSOPrecacheTests, CollectorRegistryReusesRemovedSlotsWithoutMovingLiveIndicesAndBoundsCapacity)
{
    using namespace Durin;
    const auto Before = FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath::Mobile);
    auto First = std::make_unique<FRegisterPSOCollectorCreateFunction>(&CreateMobileProbe, EShadingPath::Mobile, "FirstSlot");
    FRegisterPSOCollectorCreateFunction Second(&CreateMobileProbe, EShadingPath::Mobile, "SecondSlot");
    const auto FirstIndex = First->GetIndex(); const auto SecondIndex = Second.GetIndex();
    ASSERT_TRUE(First->IsRegistered() && Second.IsRegistered());
    First.reset();
    EXPECT_EQ(FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Mobile, FirstIndex), nullptr);
    FRegisterPSOCollectorCreateFunction Reused(&CreateMobileProbe, EShadingPath::Mobile, "ReusedSlot");
    EXPECT_EQ(Reused.GetIndex(), FirstIndex);
    EXPECT_EQ(FPSOCollectorCreateManager::GetIndex(EShadingPath::Mobile, "SecondSlot"), SecondIndex);
    std::vector<std::unique_ptr<FRegisterPSOCollectorCreateFunction>> Full;
    for (int32 Index = Before + 2; Index < FPSOCollectorCreateManager::MaxPSOCollectorCount; ++Index) {
        auto Entry = std::make_unique<FRegisterPSOCollectorCreateFunction>(&CreateMobileProbe, EShadingPath::Mobile, std::format("Capacity{}", Index));
        ASSERT_TRUE(Entry->IsRegistered()); Full.push_back(std::move(Entry));
    }
    FRegisterPSOCollectorCreateFunction Overflow(&CreateMobileProbe, EShadingPath::Mobile, "Overflow");
    EXPECT_FALSE(Overflow.IsRegistered());
}

TEST(FPSOPrecacheTests, CollectorFactoriesCreateIndependentInstancesAcrossThreadsAndForwardFeatureLevel)
{
    using namespace Durin;
    FRegisterPSOCollectorCreateFunction Registration(&CreateDeferredProbe, EShadingPath::Deferred, "RegistryProbe");
    ASSERT_TRUE(Registration.IsRegistered());
    std::vector<std::future<std::unique_ptr<IPSOCollector>>> Created;
    for (int32 Index = 0; Index < 8; ++Index) Created.push_back(std::async(std::launch::async, [&] {
        const auto Create = FPSOCollectorCreateManager::GetCreateFunction(EShadingPath::Deferred, Registration.GetIndex());
        return Create(ERHIFeatureLevel::ES3_1); // factory queries the registry again
    }));
    std::vector<std::unique_ptr<IPSOCollector>> Instances;
    for (auto& Result : Created) {
        auto Collector = Result.get(); ASSERT_TRUE(Collector);
        EXPECT_EQ(Collector->PSOCollectorIndex, Registration.GetIndex());
        EXPECT_EQ(static_cast<FRegistryProbeCollector&>(*Collector).FeatureLevel, ERHIFeatureLevel::ES3_1);
        for (const auto& Existing : Instances) EXPECT_NE(Existing.get(), Collector.get());
        Instances.push_back(std::move(Collector));
    }
}

#if PSO_PRECACHING_VALIDATE
TEST(FPSOPrecacheTests, FullPSOValidationDistinguishesMissLateHitAndFailureWithProvenance)
{
    using namespace Durin;
    using namespace PSOPrecacheValidation;
    struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    ASSERT_EQ(GDynamicRHI, nullptr);
    FDirectPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    auto Data = Pipelines.Describe(Ready);
    Data.PSOCollectorIndex = 3;
    Data.VertexFactoryType = StaticMeshFactory();
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Untracked);
    SetEnabled(true);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), -1).Result, EResult::Untracked);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Missed);
    auto Record = Track(Data); ASSERT_TRUE(Record);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::TooLate);
    FDirectPSOTestPipelines Failing(true);
    auto Failed = Failing.Request(false); ASSERT_EQ(Failed.Wait(), ERHIPipelineState::Failed);
    Observe(Record, Failed.Observation);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Failed);
    auto Successful = Track(Data);
    Observe(Successful, Ready.Observation);
    auto Hit = Check(Data.GetComputeInitializer(), 3);
    EXPECT_EQ(Hit.Result, EResult::Hit);
    EXPECT_EQ(Hit.PSOCollectorIndex, 3);
    EXPECT_EQ(Hit.VertexFactoryType, Data.VertexFactoryType);
    auto Canceled = Track(Data);
    FDirectPSOTestPipelines Retired;
    EXPECT_EQ(GDynamicRHI, nullptr);
    Observe(Canceled, Retired.CancelQueuedRequest());
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Hit);
    EXPECT_EQ(Check(Pipelines.DescribeSlot(7).GetComputeInitializer(), 3).Result, EResult::Missed);
    EXPECT_EQ(GetStatistics().Hit, 0u); // Lookup and preparation are not draw/dispatch usage.
    RecordUse(Data.GetComputeInitializer(), 3); RecordUse(Data.GetComputeInitializer(), 3);
    RecordUse(Pipelines.DescribeSlot(7).GetComputeInitializer(), 3);
    RecordUse(Pipelines.DescribeSlot(8).GetComputeInitializer(), -1);
    auto Stats = GetStatistics();
    EXPECT_EQ(Stats.Untracked, 1u); EXPECT_EQ(Stats.Missed, 1u);
    EXPECT_EQ(Stats.TooLate, 0u); EXPECT_EQ(Stats.Failed, 0u); EXPECT_EQ(Stats.Hit, 1u);
    Clear();
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Missed);
    Observe(Record, Ready.Observation); // Retired capture cannot republish into the new index.
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Missed);
}

#endif

TEST(FPSOPrecacheTests, InitializerCopiesRetainNativeInputsWithoutACollectorOwner)
{
    using namespace Durin;
    std::atomic<uint32> Destroyed = 0;
    class FObservedShader final : public FRHIShader
    {
        std::atomic<uint32>& Destroyed;
    public:
        explicit FObservedShader(std::atomic<uint32>& InDestroyed)
            : FRHIShader(FRHIShaderDesc(EShaderFrequency::Compute, {})), Destroyed(InDestroyed) {}
        ~FObservedShader() override { ++Destroyed; }
    };
    auto Shader = MakeRefCount<FObservedShader>(Destroyed);
    FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader;
    FPSOPrecacheData Data(Initializer);
    Shader = nullptr; Initializer.ComputeShader = nullptr;
    RHIFlushDeferredResources(); EXPECT_EQ(Destroyed.load(), 0u);
    auto Copy = Data;
    Data = {}; RHIFlushDeferredResources(); EXPECT_EQ(Destroyed.load(), 0u);
    Copy = {}; RHIFlushDeferredResources(); EXPECT_EQ(Destroyed.load(), 1u);
}

TEST(FPSOPrecacheTests, InitializerSettersCaptureAndReplaceOwnershipBeforeLocalOwnersDisappear)
{
    using namespace Durin;
    std::atomic<uint32> DestroyedA = 0, DestroyedB = 0;
    class FObservedShader final : public FRHIShader
    {
        std::atomic<uint32>& Destroyed;
    public:
        explicit FObservedShader(std::atomic<uint32>& Counter)
            : FRHIShader(FRHIShaderDesc(EShaderFrequency::Compute, {})), Destroyed(Counter) {}
        ~FObservedShader() override { ++Destroyed; }
    };
    FPSOPrecacheData Data;
    { auto Shader = MakeRefCount<FObservedShader>(DestroyedA);
      FComputePipelineStateInitializer Input; Input.ComputeShader = Shader;
      Data.SetComputeInitializer(Input);
    }
    RHIFlushDeferredResources(); EXPECT_EQ(DestroyedA.load(), 0u); ASSERT_TRUE(Data.IsValid());
    Data.SetComputeInitializer(Data.GetComputeInitializer()); // Borrowed self-input must survive replacement.
    auto Copy = Data;
    { auto Shader = MakeRefCount<FObservedShader>(DestroyedB);
      FComputePipelineStateInitializer Input; Input.ComputeShader = Shader;
      Data.SetComputeInitializer(Input);
    }
    ASSERT_TRUE(Data.IsValid());
    EXPECT_NE(Data.GetComputeInitializer().ComputeShader, Copy.GetComputeInitializer().ComputeShader);
    RHIFlushDeferredResources(); EXPECT_EQ(DestroyedA.load(), 0u); EXPECT_EQ(DestroyedB.load(), 0u);
    Copy = {}; RHIFlushDeferredResources(); EXPECT_EQ(DestroyedA.load(), 1u);
    Data.SetGraphicsInitializer({});
    RHIFlushDeferredResources(); EXPECT_EQ(DestroyedB.load(), 1u);
    EXPECT_EQ(Data.GetType(), FPSOPrecacheData::EType::Graphics); EXPECT_FALSE(Data.IsValid());
    static_assert(std::is_const_v<std::remove_reference_t<decltype(Data.GetGraphicsInitializer())>>);
    static_assert(std::is_const_v<std::remove_reference_t<decltype(Data.GetComputeInitializer())>>);
}

#if PSO_PRECACHING_VALIDATE
TEST(FPSOPrecacheTests, ValidationCompactsRepeatedSuccessfulCanceledAndConcurrentAttempts)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    ASSERT_EQ(GDynamicRHI, nullptr);
    FDirectPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(false); ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
    const auto Data = Pipelines.Describe(Native);
    FDirectPSOTestPipelines Retired;
    EXPECT_EQ(GDynamicRHI, nullptr);
    const auto Canceled = Retired.CancelQueuedRequest();
    for (uint32 Index = 0; Index < 2048; ++Index) {
        auto Attempt = Track(Data); Withdraw(Attempt);
        Attempt = Track(Data); Observe(Attempt, Canceled);
    }
    EXPECT_EQ(GetStatistics().Identities, 1u); EXPECT_EQ(GetStatistics().RetainedAttempts, 0u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::Failed);
    auto A = Track(Data), B = Track(Data);
    auto PendingNative = Pipelines.Request(true);
    const auto Pending = PendingNative.Observation;
    Observe(A, Pending); Withdraw(B);
    EXPECT_EQ(GetStatistics().RetainedAttempts, 1u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::TooLate);
    Pipelines.Release(); ASSERT_EQ(PendingNative.Wait(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::Hit);
    EXPECT_EQ(GetStatistics().RetainedAttempts, 0u);
    for (uint32 Index = 0; Index < 2048; ++Index) {
        Observe(Track(Data), Native.Observation); RecordUse(Data.GetComputeInitializer(), 1);
    }
    const auto Stats = GetStatistics();
    EXPECT_EQ(Stats.Identities, 1u); EXPECT_EQ(Stats.RetainedAttempts, 0u); EXPECT_EQ(Stats.Hit, 1u);
    Clear(); EXPECT_EQ(GetStatistics().Identities, 0u);
}
#endif

// These cases compile authored materials. Game exercises accepted programs in MaterialCookGameDrawTests.
#if DURIN_WITH_EDITOR
namespace
{
	class FMaterialPSOPrecacheTests : public testing::Test
	{
	protected:
		TStrongObjectPtr<DMaterial> Material{NewObject<DMaterial>()};
		FMaterialPSOPrecacheParams BaseParams;
		FMaterialPSORequestManager& Manager = FMaterialPSORequestManager::Get();

		auto SetUp() -> void override
		{
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			Material->CacheResourceShadersForRendering(BaseParams.FeatureLevel, EMaterialShaderPrecompileMode::Synchronous);
			auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, BaseParams.FeatureLevel);
			ASSERT_TRUE(Params);
			BaseParams = std::move(*Params);
			BaseParams.VertexFactoryData = FPSOPrecacheVertexFactoryData(StaticMeshFactory());
		}
	};
}

TEST_F(FMaterialPSOPrecacheTests, SharedAdmissionsWaitOnceAndReleaseEachCachedReference)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	auto Required = Pipelines.Describe(Native);
	Required.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
	auto Optional = Required;
	Optional.bRequired = false;
	Optional.Priority = EPSOPrecachePriority::Highest;
	FScopedMaterialPSORequests Scope;
	auto Params = BaseParams;
	Params.Priority = EPSOPrecachePriority::High;
	const auto First = Manager.PrecachePSOs(Params, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Optional, Required, Required};
		return {};
	});
	ASSERT_EQ(First.GetProgress().Pending, 1u);
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->ActivePriority, EPSOPrecachePriority::High);
	EXPECT_EQ(Count(), 2u);
	EXPECT_EQ(Manager.PrecachePSOs(Params, EmptyCollection).GetValue(), First.GetValue());
	Params.PrecachePSOParams.bWireframe = true;
	auto Other = Manager.PrecachePSOs(Params, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Optional, Optional};
		return {};
	});
	EXPECT_TRUE(Other.GetProgress().bRequiredReady);
	EXPECT_EQ(Count(), 2u);
	Manager.Close();
	Manager.Close();
	EXPECT_EQ(Count(), 0u);
	EXPECT_EQ(Native.GetState(), ERHIPipelineState::Pending);
}

TEST_F(FMaterialPSOPrecacheTests, RequiredRetentionUpgradeFollowsTheCurrentAttempt)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto History = Pipelines.Request(false);
	ASSERT_EQ(History.Wait(), ERHIPipelineState::Ready);
	ASSERT_TRUE(Pipelines.Request(true));
	auto Uncached = Pipelines.Describe(History);
	auto Retained = Uncached;
	Retained.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
	FScopedMaterialPSORequests Scope;
	auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Uncached, Retained};
		return {};
	});
	ASSERT_EQ(Request.GetProgress().Pending, 1u);
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(History.RequestID)->RetainCount, 1u);
	EXPECT_EQ(History.GetState(), ERHIPipelineState::Ready);
	Pipelines.Release();
	ASSERT_EQ(Pipelines.Request(false).Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	EXPECT_TRUE(Request.GetProgress().bRequiredReady);
}

TEST_F(FMaterialPSOPrecacheTests, PartialRejectionAndCloseReleaseBeforeLateCompletion)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	auto Data = Pipelines.Describe(Native);
	Data.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	FScopedMaterialPSORequests Scope;
	auto Failed = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Data, FPSOPrecacheData{}, Data};
		return {};
	});
	EXPECT_EQ(Failed.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(Count(), 0u);
	Manager.Invalidate();
	auto First = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Data, Data};
		return {};
	});
	auto Peer = Manager.PrecachePSOs(BaseParams, EmptyCollection);
	ASSERT_EQ(First.GetValue(), Peer.GetValue());
	Manager.Pump();
	EXPECT_EQ(Peer.GetProgress().Pending, 1u);
	EXPECT_EQ(Peer.GetProgress().Pipelines, 2u);
	EXPECT_EQ(Count(), 2u);
	Manager.Close();
	EXPECT_EQ(Count(), 0u);
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_EQ(First.GetProgress(), Peer.GetProgress());
}

TEST_F(FMaterialPSOPrecacheTests, CompletedRetentionEndsBeforeManagerInvalidationNotification)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	auto Data = Pipelines.Describe(Native);
	Data.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
	FScopedMaterialPSORequests Scope;
	auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Data, Data};
		return {};
	});
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	ASSERT_TRUE(Request.GetProgress().bRequiredReady);
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 2u);
	bool Stale = false;
	auto Subscription = Request.Subscribe([&] {
		if (Request.IsCurrent()) return;
		Stale = true;
		EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 0u);
	});
	Manager.Invalidate();
	EXPECT_TRUE(Stale);
}

TEST_F(FMaterialPSOPrecacheTests, SharedRequestsReportDuplicateNativeFailureOnce)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines(true);
	auto Native = Pipelines.Request(true);
	auto Data = Pipelines.Describe(Native);
	Data.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
	FScopedMaterialPSORequests Scope;
	auto First = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Data, Data};
		return {};
	});
	auto Peer = Manager.PrecachePSOs(BaseParams, EmptyCollection);
	uint32 Failures = 0;
	auto Subscription = Peer.Subscribe([&] {
		if (Peer.GetProgress().State != EMaterialPSOPrecacheState::Failed) return;
		++Failures;
		EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 0u);
		EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	});
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Failed);
	Manager.Pump();
	EXPECT_EQ(Failures, 1u);
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(Peer.GetProgress().Failed, 1u);
	EXPECT_EQ(First.GetProgress(), Peer.GetProgress());
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 0u);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSOInitializerValidationAndInvalidationPrecedePublication)
{
    using namespace Durin;
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [](const auto&, auto& Items) -> FPSOCollectorResult {
        Items.emplace_back();
        return {};
    });
    EXPECT_EQ(Request.GetDiagnostic(), "Invalid PSO precache initializer or priority.");
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    EXPECT_FALSE(Request.GetProgress().bRequiredReady);

    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false);
    ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    Manager.Invalidate();
    Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Manager.Invalidate();
        Items = {Pipelines.Describe(Ready)};
        return {};
    });
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    EXPECT_FALSE(Request.GetProgress().bRequiredReady);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSOSubscriptionsDetachIndependentlyAndAllowReentry)
{
    using namespace Durin;
    FScopedMaterialPSORequests Scope;
    auto First = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    auto Second = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    ASSERT_EQ(First.GetValue(), Second.GetValue());
    uint32 FirstChanges = 0, SecondChanges = 0;
    auto A = First.Subscribe([&] { ++FirstChanges; (void)Manager.GetPendingRequestCount(); });
    auto B = Second.Subscribe([&] { ++SecondChanges; (void)Manager.GetPendingRequestCount(); });
    EXPECT_EQ(FirstChanges, 1u); EXPECT_EQ(SecondChanges, 1u);
    A.reset();
    Manager.Invalidate();
    EXPECT_EQ(FirstChanges, 1u);
    EXPECT_EQ(SecondChanges, 2u);
    EXPECT_EQ(Second.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST_F(FMaterialPSOPrecacheTests, ComponentPSONotificationsIgnoreReplacedAndDestroyedJobSets)
{
    using namespace Durin;
    FScopedMaterialPSORequests Scope;
    auto First = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    FPSOPrecacheComponentData Component;
    uint32 OldChanges = 0, NewChanges = 0, DestroyedChanges = 0;
    Component.SetMaterialPSOPrecacheData({First}, {}, [&] { ++OldChanges; });
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    const auto OldBefore = OldChanges;
    std::thread RetireOld([&] { Manager.Invalidate(); }); RetireOld.join();
    Component.Reset();
    auto Second = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    Component.SetMaterialPSOPrecacheData({Second}, {}, [&] { ++NewChanges; });
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    EXPECT_EQ(OldChanges, OldBefore);
    EXPECT_EQ(NewChanges, 1u);
    {
        FPSOPrecacheComponentData Destroyed;
        Destroyed.SetMaterialPSOPrecacheData({Second}, {}, [&] { ++DestroyedChanges; });
        FPSOPrecacheComponentData::DispatchOwnerNotifications();
        std::thread RetireCurrent([&] { Manager.Invalidate(); }); RetireCurrent.join();
    }
    const auto BeforeDestroyDispatch = DestroyedChanges;
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    EXPECT_EQ(DestroyedChanges, BeforeDestroyDispatch);
    EXPECT_EQ(NewChanges, 2u);
}

TEST_F(FMaterialPSOPrecacheTests, EquivalentRequestsReuseCoverageAcrossManyVertexLayouts)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	uint32 Collections = 0;
	auto Collect = [&](const auto& Params, auto&) -> FPSOCollectorResult {
		EXPECT_TRUE(Params.VertexFactoryData.CustomDefaultVertexElements.has_value());
		++Collections;
		return {};
	};
	auto First = Manager.PrecachePSOs(BaseParams, Collect);
	ASSERT_TRUE(First.IsValid());
	for (uint16 Index = 0; Index < 600; ++Index)
	{
		auto Other = BaseParams;
		FVertexDeclarationElementList Layout{};
		Layout[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, uint16(64 + Index));
		Other.VertexFactoryData.CustomDefaultVertexElements = Layout;
		auto Request = Manager.PrecachePSOs(Other, Collect);
		EXPECT_TRUE(Request.IsValid());
		EXPECT_NE(First.GetValue(), Request.GetValue());
		auto Peer = Manager.PrecachePSOs(BaseParams, Collect);
		EXPECT_EQ(Peer.GetValue(), First.GetValue());
	}
	EXPECT_EQ(Collections, 601u);
	auto Changed = BaseParams;
	Changed.PreparationConfig.Settings.bHitProxy = !Changed.PreparationConfig.Settings.bHitProxy;
	EXPECT_NE(Manager.PrecachePSOs(Changed, Collect).GetValue(), First.GetValue());
	EXPECT_TRUE(First.GetProgress().bRequiredReady);
	const auto Id = First.GetValue();
	First = {};
	EXPECT_EQ(Manager.PrecachePSOs(BaseParams, Collect).GetValue(), Id);
	EXPECT_EQ(Collections, 602u);
}

TEST_F(FMaterialPSOPrecacheTests, EquivalentVertexLayoutsShareMaterialPSOWork)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false);
	ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
	FScopedMaterialPSORequests Scope;
	uint32 Collections = 0;
	auto First = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		++Collections;
		Items.push_back(Pipelines.Describe(Ready, true));
		return {};
	});
	auto Params = BaseParams;
	Params.VertexFactoryData.CustomDefaultVertexElements = *Params.VertexFactoryData.GetVertexElements();
	auto Peer = Manager.PrecachePSOs(Params, EmptyCollection);
	ASSERT_NE(First.GetValue(), 0u);
	EXPECT_EQ(First.GetValue(), Peer.GetValue());
	EXPECT_EQ(First.GetProgress(), Peer.GetProgress());
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.Invalidate();
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_NE(Manager.PrecachePSOs(Params, EmptyCollection).GetValue(), Peer.GetValue());
	Manager.Close();
	EXPECT_EQ(Manager.PrecachePSOs(Params, EmptyCollection).GetValue(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, ComponentResetLeavesSharedCompletionSubscribed)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	auto First = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items.push_back(Pipelines.Describe(Native));
		return {};
	});
	auto Peer = Manager.PrecachePSOs(BaseParams, EmptyCollection);
	ASSERT_EQ(First.GetValue(), Peer.GetValue());
	FPSOPrecacheComponentData Removed, Active;
	uint32 RemovedChanges = 0, ActiveChanges = 0, Completed = 0;
	Removed.SetMaterialPSOPrecacheData({First}, {}, [&] { ++RemovedChanges; });
	Active.SetMaterialPSOPrecacheData({Peer}, [&] { ++Completed; }, [&] { ++ActiveChanges; });
	FPSOPrecacheComponentData::DispatchOwnerNotifications();
	ASSERT_TRUE(Active.IsPSOPrecaching());
	Removed.Reset();
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	std::thread Pump([&] { Manager.Pump(); });
	Pump.join();
	FPSOPrecacheComponentData::DispatchOwnerNotifications();
	EXPECT_EQ(RemovedChanges, 1u);
	EXPECT_EQ(ActiveChanges, 2u);
	EXPECT_EQ(Active.Poll(), EMaterialPSOPrecacheState::Ready);
	EXPECT_EQ(Active.Poll(), EMaterialPSOPrecacheState::Ready);
	EXPECT_EQ(Completed, 1u);
}

TEST_F(FMaterialPSOPrecacheTests, ComponentPSOSetsWaitOnlyForRequiredWorkAndIgnoreLateBatches)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false);
	ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
	auto Required = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	auto First = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Pipelines.Describe(Ready, false), Pipelines.Describe(Required)};
		return {};
	});
	const auto Waiting = First.GetProgress();
	EXPECT_EQ(Waiting.Pipelines, 2u);
	EXPECT_EQ(Waiting.Pending, 1u);
	EXPECT_EQ(Waiting.State, EMaterialPSOPrecacheState::Pending);
	Pipelines.Release();
	ASSERT_EQ(Required.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	const auto Completed = First.GetProgress();
	EXPECT_EQ(Completed.Pending, 0u);
	ASSERT_EQ(Completed.State, EMaterialPSOPrecacheState::Ready);
	EXPECT_TRUE(Completed.bRequiredReady);
	FPSOPrecacheComponentData Component, Peer;
	uint32 OldCallbacks = 0, NewCallbacks = 0;
	Component.SetMaterialPSOPrecacheData({First}, [&] { ++OldCallbacks; });
	Peer.SetMaterialPSOPrecacheData({First});
	const auto OldBatch = Component.GetLatestJobSet();
	EXPECT_FALSE(Component.IsPSOPrecaching());
	EXPECT_TRUE(Component.IsReadyForProxyCreation());
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Ready);
	auto Params = BaseParams; Params.PrecachePSOParams.bWireframe = true;
	auto New = Manager.PrecachePSOs(Params, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready, true)};
        return {}; });
	Component.SetMaterialPSOPrecacheData({New}, [&] { ++NewCallbacks; });
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Ready);
	EXPECT_EQ(NewCallbacks, 1u);
	Component.Poll(); EXPECT_EQ(NewCallbacks, 1u);
	Manager.Pump();
	EXPECT_FALSE(Component.SetLatestJobSetCompleted(OldBatch));
	EXPECT_EQ(OldCallbacks, 1u);
	EXPECT_EQ(Peer.Poll(), EMaterialPSOPrecacheState::Ready);
	Component.Reset();
	EXPECT_FALSE(Component.IsReadyForProxyCreation());
	EXPECT_EQ(Peer.Poll(), EMaterialPSOPrecacheState::Ready);
	Component.SetMaterialPSOPrecacheData({New}, [&] { Component.Reset(); });
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Canceled);
	auto Ephemeral = std::make_unique<FPSOPrecacheComponentData>();
	Ephemeral->SetMaterialPSOPrecacheData({New}, [&] { Ephemeral.reset(); });
	auto* Completing = Ephemeral.get();
	EXPECT_EQ(Completing->Poll(), EMaterialPSOPrecacheState::Canceled);
	Manager.Close();
}

TEST_F(FMaterialPSOPrecacheTests, FailedCollectionDiscardsPartialOutput)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	const auto Request = Manager.PrecachePSOs(BaseParams, [](const auto&, auto& Items) -> FPSOCollectorResult {
		Items.emplace_back();
		return std::unexpected("Material shader lookup failed.");
	});
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(Request.GetDiagnostic(), "Material shader lookup failed.");
	EXPECT_EQ(Request.GetProgress().Pipelines, 0u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSOFailuresRemainObservableAndRequestsHaveNoAggregateCountLimit)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
	FScopedMaterialPSORequests Scope;
	auto Failure = Manager.PrecachePSOs(BaseParams, [](const auto&, auto&) -> FPSOCollectorResult { return std::unexpected("fixture collection failure"); });
	EXPECT_EQ(Failure.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_FALSE(Failure.GetProgress().bRequiredReady);
	EXPECT_EQ(Failure.GetDiagnostic(), "fixture collection failure");
	FPSOPrecacheComponentData Component;
	Component.SetMaterialPSOPrecacheData({Failure});
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Failed);
	EXPECT_FALSE(Component.IsReadyForProxyCreation());
	Manager.Invalidate();
	std::vector<FMaterialPSOPrecacheRequest> Requests;
	uint32 Collections = 0;
	for (size_t Index = 0; Index < 512; ++Index)
	{
		auto Params = BaseParams;
		FVertexDeclarationElementList Elements{};
		Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, uint16(16 + Index));
		Params.VertexFactoryData.CustomDefaultVertexElements = Elements;
		Requests.push_back(Manager.PrecachePSOs(Params, [&](const auto&, auto& Items) -> FPSOCollectorResult {
			++Collections;
			Items = {Pipelines.Describe(Ready, true)};
			return {};
		}));
		ASSERT_NE(Requests.back().GetValue(), 0u);
	}
	EXPECT_NE(Manager.PrecachePSOs(BaseParams, EmptyCollection).GetValue(), 0u);
	EXPECT_EQ(Collections, 512u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	for (const auto& Request : Requests) EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	// Retaining all completed observations neither occupies active capacity nor
	// causes their collectors to run on later frames.
	Manager.Pump();
	Requests.clear();
	Manager.Pump();
	EXPECT_NE(Manager.PrecachePSOs(BaseParams, EmptyCollection).GetValue(), 0u);
	Manager.Close();
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSOCompletionReleasesPipelinesAndResourcesButKeepsSharedStatus)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
	const auto ID = Ready.RequestID;

	FScopedMaterialPSORequests Scope;
	auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready, true)};
        return {};
	});
	Ready = {};
	const auto Status = PipelineStateCache::GetPrecacheStatus(ID);
	ASSERT_TRUE(Status);
	EXPECT_EQ(Status->RetainCount, 0u);
	EXPECT_EQ(Request.GetProgress().Pipelines, 1u);
	EXPECT_TRUE(Request.GetProgress().bRequiredReady);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	const auto Peer = Manager.PrecachePSOs(BaseParams, EmptyCollection);
	EXPECT_EQ(Peer.GetValue(), Request.GetValue());
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.Invalidate();
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST_F(FMaterialPSOPrecacheTests, AdmissionCollectsOnceWhileNativeCompilationIsPending)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Gated = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	uint32 Collections = 0;
	auto Collect = [&](const auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pipelines.Describe(Gated, true)};
        return {};
	};
	std::vector<FMaterialPSOPrecacheRequest> Requests;
	for (uint32 Index = 0; Index < 24; ++Index)
	{
		auto Params = BaseParams; Params.PreparationConfig.Version = Index;
		Requests.push_back(Manager.PrecachePSOs(Params, Collect));
	}
	for (uint32 Frame = 0; Frame < 5; ++Frame) Manager.Pump();
	EXPECT_EQ(Collections, 24u);
	Pipelines.Release(); ASSERT_EQ(Gated.Wait(), ERHIPipelineState::Ready);
	for (uint32 Frame = 0; Frame < 4; ++Frame) Manager.Pump();
	EXPECT_EQ(Collections, 24u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSOAcceptsWorkBeyondFormerNativeQueueCapacity)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Gated = Pipelines.Request(true);
	std::vector<FPSOPrecacheRequestResult> Occupied;
	for (uint32 Slot = 0; Slot < 254; ++Slot)
	{
		auto Result = Pipelines.TryRequestSlot(Slot); ASSERT_TRUE(Result);
		Occupied.push_back(Result);
	}
	FScopedMaterialPSORequests Scope;
	uint32 Collections = 0;
	auto Collect = [&](const auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pipelines.DescribeSlot(254), Pipelines.DescribeSlot(255)};
        return {};
	};
	auto Request = Manager.PrecachePSOs(BaseParams, Collect);
	Manager.Pump(); Manager.Pump();
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Request.GetProgress().Pipelines, 2u);
	EXPECT_GE(Request.GetProgress().Pending, 1u);
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Pending);
	Pipelines.Release(); ASSERT_EQ(Gated.Wait(), ERHIPipelineState::Ready);
	for (auto& Pipeline : Occupied) ASSERT_EQ(Pipeline.Wait(), ERHIPipelineState::Ready);

	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (Request.GetProgress().State == EMaterialPSOPrecacheState::Pending && std::chrono::steady_clock::now() < Deadline)
	{
		Manager.Pump(); std::this_thread::yield();
	}
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);

}

TEST_F(FMaterialPSOPrecacheTests, MaterialEditRetiresAllSharedRequestsBeforeNotification)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	auto Params = BaseParams;
	auto First = Manager.PrecachePSOs(Params, EmptyCollection);
	auto Peer = Manager.PrecachePSOs(Params, EmptyCollection);
	Params.PrecachePSOParams.bWireframe = !Params.PrecachePSOParams.bWireframe;
	auto Other = Manager.PrecachePSOs(Params, EmptyCollection);
	ASSERT_NE(Other.GetValue(), First.GetValue());
	ASSERT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	uint32 Releases = 0;
	auto Subscription = Peer.Subscribe([&] {
		if (Peer.IsCurrent()) return;
		++Releases;
		EXPECT_FALSE(First.IsCurrent());
		EXPECT_FALSE(Other.IsCurrent());
		EXPECT_FALSE(Manager.PrecachePSOs(Params, EmptyCollection).IsValid());
	});
	auto Properties = Material->GetStaticProperties();
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_EQ(Releases, 1u);
	EXPECT_EQ(Other.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST_F(FMaterialPSOPrecacheTests, RemovingDepthOverrideRetiresOnlyTheChildRequest)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
	FMaterialPropertyOverrides Depth;
	Depth.bOverrideDepthWritePolicy = true;
	Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Child->SetParentAndPropertyOverrides(Material.Get(), Depth));
	auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Child, BaseParams.FeatureLevel);
	ASSERT_TRUE(Params);
	Params->VertexFactoryData = BaseParams.VertexFactoryData;
	ASSERT_EQ(Params->Material->GetGameThreadShaderMap(), BaseParams.Material->GetGameThreadShaderMap());

	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	auto Collect = [&](const auto&, auto& Items) -> FPSOCollectorResult {
		auto Data = Pipelines.Describe(Native);
		Data.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
		Items.push_back(Data);
		return {};
	};
	FScopedMaterialPSORequests Scope;
	const auto Parent = Manager.PrecachePSOs(BaseParams, Collect);
	const auto Override = Manager.PrecachePSOs(*Params, Collect);
	ASSERT_TRUE(Parent.IsValid() && Override.IsValid());
	EXPECT_NE(Parent.GetValue(), Override.GetValue());
	EXPECT_EQ(Count(), 2u);
	ASSERT_TRUE(Child->SetPropertyOverrides({}));
	EXPECT_FALSE(Override.IsCurrent());
	EXPECT_EQ(Count(), 1u);
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	EXPECT_TRUE(Parent.GetProgress().bRequiredReady);
	EXPECT_EQ(Count(), 1u);
	Manager.Close();
	EXPECT_EQ(Count(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, AssetDestructionReleasesPendingPSOsBeforeResourceDeletion)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	const auto Owners = BaseParams.Material.use_count();
	auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
		auto Data = Pipelines.Describe(Native);
		Data.InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
		Items.push_back(Data);
		return {};
	});
	ASSERT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Pending);
	EXPECT_EQ(BaseParams.Material.use_count(), Owners);
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	ASSERT_EQ(Count(), 1u);
	uint32 Changes = 0;
	auto Subscription = Request.Subscribe([&] { ++Changes; });

	// Keep the resource alive like a queued proxy update while its asset goes away.
	auto* Asset = Material.Get();
	Material.Reset();
	MarkObjectHierarchyAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(BaseParams.Material->GetGameThreadShaderMap());
	EXPECT_FALSE(Manager.PrecachePSOs(BaseParams, EmptyCollection).IsValid());
	EXPECT_EQ(Count(), 0u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	BaseParams.Material.reset();
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_EQ(Count(), 0u);
	EXPECT_EQ(Changes, 1u); // Initial observation only.
}

TEST_F(FMaterialPSOPrecacheTests, LateCollectorCannotPublishOverSameKeyAfterClear)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	FMaterialPSOPrecacheRequest Replacement;
	const auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto& Input, auto& Items) -> FPSOCollectorResult {
		std::thread InvalidateRequests([&] { Manager.Invalidate(); });
		InvalidateRequests.join();
		EXPECT_TRUE(Input.Material);
		Replacement = Manager.PrecachePSOs(Input, EmptyCollection);
		Items.emplace_back();
		return {};
	});
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_EQ(Request.GetProgress().Pipelines, 0u);
	EXPECT_NE(Replacement.GetValue(), Request.GetValue());
	EXPECT_TRUE(Replacement.GetProgress().bRequiredReady);
	EXPECT_EQ(Manager.PrecachePSOs(BaseParams, EmptyCollection).GetValue(), Replacement.GetValue());
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, ClosedManagerRejectsWorkAndLateMaterialDetachIsSilent)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	auto Old = Manager.PrecachePSOs(BaseParams, EmptyCollection);
	ASSERT_TRUE(Old.IsValid());
	Manager.Close();
	ASSERT_FALSE(Old.IsCurrent());
	EXPECT_FALSE(Manager.PrecachePSOs(BaseParams, EmptyCollection).IsValid());
	uint32 Changes = 0;
	auto Subscription = Old.Subscribe([&] { ++Changes; });
	auto* Asset = Material.Get();
	Material.Reset();
	MarkObjectHierarchyAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(BaseParams.Material->GetGameThreadShaderMap());
	EXPECT_EQ(Changes, 1u);
}

TEST_F(FMaterialPSOPrecacheTests, OptionalPSOAdmissionFailuresDoNotWithholdRequiredPipelines)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false);
    ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        auto Optional = Pipelines.Describe(Ready, false);
        Optional.SetComputeInitializer({});
        FPSOPrecacheData InvalidGraphics;
        InvalidGraphics.bRequired = false;
        Items = {Pipelines.Describe(Ready), Optional, InvalidGraphics};
        return {};
    });
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);
    EXPECT_TRUE(Request.GetProgress().bRequiredReady);
    EXPECT_EQ(Request.GetProgress().Pending, 0u);
    EXPECT_EQ(Request.GetProgress().Failed, 0u);
    EXPECT_TRUE(Request.GetDiagnostic().empty());
    FPSOPrecacheComponentData Component;
    Component.SetMaterialPSOPrecacheData({Request});
    EXPECT_TRUE(Component.IsReadyForProxyCreation());
    Manager.Invalidate();
    EXPECT_FALSE(Component.IsReadyForProxyCreation());
}

TEST_F(FMaterialPSOPrecacheTests, MaterialPSORequestsDoNotShareDifferentSceneFeatureLevels)
{
    using namespace Durin;
    FScopedMaterialPSORequests Scope;
    const auto& High = BaseParams;
    constexpr auto Level = ERHIFeatureLevel::ES3_1;
    Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
    auto Low = FMaterialPSOPrecacheParams::FromMaterial(*Material, Level);
    ASSERT_TRUE(Low);
    Low->VertexFactoryData = High.VertexFactoryData;
    auto HighRequest = Manager.PrecachePSOs(High, EmptyCollection);
    auto LowRequest = Manager.PrecachePSOs(*Low, EmptyCollection);
    ASSERT_TRUE(HighRequest.IsValid());
    ASSERT_TRUE(LowRequest.IsValid());
    EXPECT_NE(HighRequest.GetValue(), LowRequest.GetValue());
    EXPECT_EQ(Manager.PrecachePSOs(High, EmptyCollection).GetValue(), HighRequest.GetValue());
    EXPECT_EQ(Manager.PrecachePSOs(*Low, EmptyCollection).GetValue(), LowRequest.GetValue());
    auto Invalid = High;
    Invalid.FeatureLevel = static_cast<ERHIFeatureLevel>(255);
    EXPECT_FALSE(Manager.PrecachePSOs(Invalid, EmptyCollection).IsValid());
}
TEST_F(FMaterialPSOPrecacheTests, ComponentPriorityBoostReachesSharedMaterialCollectionAndNativeWork)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	FScopedMaterialPSORequests Scope;
	auto Native = Pipelines.Request(true);
	std::vector<bool> Order;
	auto Collect = [&](const auto& Input, auto& Items) -> FPSOCollectorResult {
		Order.push_back(Input.PrecachePSOParams.bWireframe);
		Items.push_back(Pipelines.Describe(Native, true));
		return {};
	};
	auto Ordinary = Manager.PrecachePSOs(BaseParams, Collect);
	auto Params = BaseParams; Params.PrecachePSOParams.bWireframe = true;
	auto Urgent = Manager.PrecachePSOs(Params, Collect);
	auto Peer = Manager.PrecachePSOs(Params, Collect);
	EXPECT_EQ(Order, (std::vector<bool>{false, true}));
	FPSOPrecacheComponentData Component;
	Component.SetMaterialPSOPrecacheData({Urgent});
	EXPECT_TRUE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest));
	Peer.BoostPriority(EPSOPrecachePriority::Low);
	EXPECT_EQ(Peer.GetPriority(), EPSOPrecachePriority::Highest);
	Manager.Pump();
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->ActivePriority, EPSOPrecachePriority::Highest);
	EXPECT_FALSE(Component.IsReadyForProxyCreation());
	Pipelines.Release(); EXPECT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	Manager.Pump();
	EXPECT_TRUE(Component.IsReadyForProxyCreation());
	EXPECT_FALSE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest));
}

TEST_F(FMaterialPSOPrecacheTests, PreparationConfigVersionInvalidatesReadyCoverageBeforeResourceRetirement)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	Manager.SetPreparationConfigVersion(1);
	auto Params = BaseParams;
	Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
	Params.PreparationConfig.Version = 1;
	auto Old = Manager.PrecachePSOs(Params, [](const auto&, auto&) -> FPSOCollectorResult {
		return {};
	});
	ASSERT_TRUE(Old.GetProgress().bRequiredReady);
	EXPECT_EQ(Old.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.SetPreparationConfigVersion(2);
	EXPECT_FALSE(Old.IsCurrent());
	EXPECT_FALSE(Old.GetProgress().bRequiredReady);
	EXPECT_EQ(Old.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_FALSE(Manager.PrecachePSOs(Params, EmptyCollection).IsValid());
	Params.PreparationConfig.Version = 2;
	Params.PreparationConfig.Settings.bHybrid = false;
	auto Current = Manager.PrecachePSOs(Params, [](const auto& Snapshot, auto&) -> FPSOCollectorResult {
		EXPECT_EQ(Snapshot.PreparationConfig.Version, 2u);
		EXPECT_FALSE(Snapshot.PreparationConfig.Settings.bHybrid);
		return {};
	});
	ASSERT_TRUE(Current.IsValid());
	EXPECT_NE(Current.GetValue(), Old.GetValue());
	Manager.InvalidateOutdatedPreparationConfigs();
	EXPECT_TRUE(Current.IsCurrent());
	EXPECT_TRUE(Current.GetProgress().bRequiredReady);
}

TEST_F(FMaterialPSOPrecacheTests, PreparationConfigSnapshotParticipatesInSharingAndPreservesFailureDiagnostics)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	Manager.SetPreparationConfigVersion(1);
	auto Params = BaseParams;
	Params.PreparationConfig.Version = 1;
	Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
	auto Fail = [](const auto&, auto&) -> FPSOCollectorResult { return std::unexpected("Fixture collection failure"); };
	auto First = Manager.PrecachePSOs(Params, Fail);
	Params.PreparationConfig.bSupportsWireframe = false;
	auto Second = Manager.PrecachePSOs(Params, Fail);
	EXPECT_NE(First.GetValue(), Second.GetValue());
	ASSERT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	Manager.SetPreparationConfigVersion(2);
	Manager.InvalidateOutdatedPreparationConfigs();
	EXPECT_FALSE(First.IsCurrent());
	EXPECT_FALSE(First.GetProgress().bRequiredReady);
	EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(First.GetDiagnostic(), "Fixture collection failure");
}

TEST_F(FMaterialPSOPrecacheTests, OptionalCompilationDoesNotBlockNewUrgentRequiredCollection)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    auto Optional = Pipelines.Request(true);
    FScopedMaterialPSORequests Scope;
    auto Collect = [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready), Pipelines.Describe(Optional, false)};
        return {};
    };
    std::vector<FMaterialPSOPrecacheRequest> Requests;
    for (uint32 Index = 0; Index < 8; ++Index) {
        auto Params = BaseParams; Params.PreparationConfig.Version = Index;
        Requests.push_back(Manager.PrecachePSOs(Params, Collect));
    }
    Manager.Pump();
    EXPECT_EQ(Optional.GetState(), ERHIPipelineState::Pending);
    for (const auto& Request : Requests) EXPECT_TRUE(Request.GetProgress().bRequiredReady);
    auto Params = BaseParams; Params.PreparationConfig.Version = 99;
    Params.Priority = EPSOPrecachePriority::Highest;
    auto Urgent = Manager.PrecachePSOs(Params, Collect);
    Manager.Pump();
    EXPECT_TRUE(Urgent.GetProgress().bRequiredReady);
    EXPECT_EQ(Urgent.GetProgress().State, EMaterialPSOPrecacheState::Ready);
}

TEST_F(FMaterialPSOPrecacheTests, LargeOptionalCoverageAndComponentSetsDoNotRejectRequiredWork)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items.push_back(Pipelines.Describe(Ready));
        for (uint32 Index = 0; Index < 128; ++Index) Items.push_back(Pipelines.Describe(Ready, false));
        return {};
    });
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);
    EXPECT_EQ(Request.GetProgress().Pipelines, 129u);
    FPSOPrecacheComponentData Component;
    Component.SetMaterialPSOPrecacheData(std::vector<FMaterialPSOPrecacheRequest>(512, Request));
    EXPECT_TRUE(Component.IsReadyForProxyCreation());
}

#if PSO_PRECACHING_VALIDATE
TEST_F(FMaterialPSOPrecacheTests, MaterialSubmissionPublishesValidationBeforeReleasingNativeObservations)
{
    using namespace Durin;
    using namespace PSOPrecacheValidation;
    SetEnabled(true);
    struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    auto Pending = Pipelines.Request(true);
    auto Optional = Pipelines.Describe(Pending, false);
    Optional.PSOCollectorIndex = 4;
    auto Required = Pipelines.Describe(Ready);
    Required.PSOCollectorIndex = 9;
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Optional, Required};
        return {};
    });
    ASSERT_TRUE(Request.GetProgress().bRequiredReady);
    const auto Hit = Check(Required.GetComputeInitializer(), -1);
    EXPECT_EQ(Hit.Result, EResult::Hit);
    EXPECT_EQ(Hit.PSOCollectorIndex, 9);
    const auto Late = Check(Optional.GetComputeInitializer(), -1);
    EXPECT_EQ(Late.Result, EResult::TooLate);
    EXPECT_EQ(Late.PSOCollectorIndex, 4);
}
#endif

TEST_F(FMaterialPSOPrecacheTests, ReentrantAdmissionSharesWorkAndConfigChangesDiscardCollection)
{
    using namespace Durin;
    FScopedMaterialPSORequests Scope;
    Manager.SetPreparationConfigVersion(1);
    auto Params = BaseParams;
    Params.PreparationConfig.Version = 1;
    Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
    FMaterialPSOPrecacheRequest Peer;
    FMaterialPSOPrecacheSubscription Subscription;
    uint32 Notifications = 0;
    auto First = Manager.PrecachePSOs(Params, [&](const auto& Input, auto& Items) -> FPSOCollectorResult {
        Peer = Manager.PrecachePSOs(Input, EmptyCollection);
        EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Pending);
        Subscription = Peer.Subscribe([&] { ++Notifications; });
        Manager.SetPreparationConfigVersion(2);
        Items.emplace_back();
        return {};
    });
    EXPECT_EQ(First.GetValue(), Peer.GetValue());
    EXPECT_EQ(Notifications, 2u);
    EXPECT_FALSE(Peer.IsCurrent());
    EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    EXPECT_EQ(First.GetProgress().Pipelines, 0u);
}

#if PSO_PRECACHING_VALIDATE
TEST_F(FMaterialPSOPrecacheTests, RejectedBatchWithdrawsValidationForRequiredAndOptionalPSOs)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    Pipelines.Close();
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items.push_back(Pipelines.Describe(Ready));
        for (uint32 Index = 0; Index < 8; ++Index) { auto Data = Pipelines.DescribeSlot(Index); Data.bRequired = false; Items.push_back(Data); }
        return {};
    });
    EXPECT_EQ(Request.GetProgress().Pipelines, 9u);
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    Request = {};
    Manager.Pump();
    EXPECT_EQ(Check(Pipelines.DescribeSlot(7).GetComputeInitializer(), 4).Result, EResult::Failed);
}

TEST_F(FMaterialPSOPrecacheTests, NativeCompletionAndValidationWithdrawalAreVisibleWithoutAnotherMaterialPump)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(true);
    const auto Data = Pipelines.Describe(Native);
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Data};
        return {};
    });
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Pipelines.Release(); ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    const auto Id = Request.GetValue();
    Request = {}; Native = {}; Manager.Pump();
    auto Rejoined = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    EXPECT_EQ(Rejoined.GetValue(), Id);
    EXPECT_TRUE(Rejoined.GetProgress().bRequiredReady);
    EXPECT_EQ(Rejoined.GetProgress().Pending, 0u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    // Outcome observation retains readiness independently of the native object.
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    auto A = Track(Pipelines.Describe(Ready)), B = Track(Pipelines.Describe(Ready));
    Withdraw(A);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::TooLate);
    Observe(B, Ready.Observation);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::Hit);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialRetainsSharedCompilationAcrossRequestRelease)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(true);
    const auto Data = Pipelines.Describe(Native);
    const auto Outcome = Native.Observation;
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, [&](const auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Data};
        return {};
    });
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    const auto Id = Request.GetValue();
    Request = {}; Native = {}; Manager.Pump();
    auto Rejoined = Manager.PrecachePSOs(BaseParams, EmptyCollection);
    EXPECT_EQ(Rejoined.GetValue(), Id);
    EXPECT_EQ(Rejoined.GetProgress().Pending, 1u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Pipelines.Release();
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (Outcome.GetState() == ERHIPipelineState::Pending
        && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
    EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
}
#endif

TEST_F(FMaterialPSOPrecacheTests, PumpForwardsBoostToRequiredNativeWork)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Required = Pipelines.Request(true);
    bool CheckPromotion = false, Prepared = false;
    FScopedMaterialPSORequests Scope;
    auto Collect = [&](const auto& P, auto& Items) -> FPSOCollectorResult {
        if (CheckPromotion) { EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Required.RequestID)->ActivePriority, EPSOPrecachePriority::Highest); Prepared = true; }
        Items.push_back(Pipelines.Describe(Required, P.PreparationConfig.Version < 1));
        return {};
    };
    auto Params = BaseParams;
    auto Request = Manager.PrecachePSOs(Params, Collect);
    Manager.Pump();
    ASSERT_EQ(PipelineStateCache::GetPrecacheStatus(Required.RequestID)->ActivePriority, EPSOPrecachePriority::Medium);
    Request.BoostPriority(EPSOPrecachePriority::Highest);
    Params.PreparationConfig.Version = 2;
    CheckPromotion = true; Manager.Pump();
    auto Other = Manager.PrecachePSOs(Params, Collect);
    EXPECT_TRUE(Prepared);
    EXPECT_TRUE(Other.GetProgress().bRequiredReady);
}
#endif
