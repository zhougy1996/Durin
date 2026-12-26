#include "Materials/MaterialInterface.h"
#if DURIN_WITH_EDITOR
#include "DObject/DObjectGlobals.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/StrongObjectPtr.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#endif
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "StaticMesh/LocalVertexFactory.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecacheMaterial.h"
#include "Tasks/Task.h"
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
		FScopedMaterialPSORequests() { FMaterialPSORequestManager::Get().Open(1); }
		~FScopedMaterialPSORequests() { FMaterialPSORequestManager::Get().Close(); }
	};

	class FMaterialPSOTestRHI final : public FDynamicRHI
	{
	public:
		FMaterialPSOTestRHI(FRHICapabilities Caps, FRHIPipelineCompileBackend Backend)
		{
			Caps.FeatureLevel = ERHIFeatureLevel::SM5;
			Caps.SupportedTextureDimensions = ERHITextureDimensionFlags::Texture2D | ERHITextureDimensionFlags::TextureCube;
			Caps.MaxTextureDimension2D = 4096;
			Caps.MaxTextureDimensionCube = 4096;
			Caps.MaxTextureArrayLayers = 256;
			Caps.ColorSampleCounts = Caps.DepthSampleCounts = ERHISampleCountFlags::Samples1;
			PublishCapabilities(Caps);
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
	public:
		FShaderRHIRef Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
	};

#if DURIN_WITH_EDITOR
	class FCachedComputeCollector final : public IPSOCollector
	{
	public:
		auto CollectPSOInitializers(const FMaterialPSOPrecacheParams&, FPSOPrecacheDataArray& Out) -> void override
		{
			const auto* RHI = dynamic_cast<FMaterialPSOTestRHI*>(GDynamicRHI);
			if (!RHI) return;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = RHI->Shader;
			Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 8u});
			Out.emplace_back(Input).InMemoryMode = EPSOPrecacheInMemoryMode::Cached;
		}
	};
	const FRegisterPSOCollectorCreateFunction RegisterCachedCompute{
		+[]() -> std::unique_ptr<IPSOCollector> { return std::make_unique<FCachedComputeCollector>(); },
		EShadingPath::Deferred};
#endif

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
			if constexpr (std::is_same_v<TOwner, FMaterialPSOTestRHI>) Shader = Owner->Shader;
			else Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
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
		auto Describe(const FPSOPrecacheRequestResult& Pipeline) const -> const FPSOPrecacheData&
		{
			return Descriptions.at(Pipeline.RequestID.Index);
		}
		auto DescribeSlot(uint32 Slot) const -> FPSOPrecacheData
		{
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, Slot, ERHIBindingType::UniformBuffer);
			return FPSOPrecacheData(Input);
		}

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
	std::vector<Tasks::FTask> CompileEvents;
	FMaterialPSOPrecacheParams Params;
	Params.PreparationConfig.Version = 1;
	Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
	Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(StaticMeshFactory());
	EXPECT_FALSE(Manager.PrecachePSOs(Params, CompileEvents));
	Params.Material = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{Params.FeatureLevel});
	EXPECT_FALSE(Manager.PrecachePSOs(Params, CompileEvents));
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
	const auto Fixed = FPSOPrecacheVertexFactoryData(&Local->GetType()).GetDefaultVertexElements();
	ASSERT_TRUE(Fixed);
	auto Custom = *Fixed;
	Custom[0].Stride += 4;
	const FPSOPrecacheVertexFactoryData Snapshot(&Local->GetType(), Custom);
	ASSERT_TRUE(Snapshot.GetDefaultVertexElements());
	EXPECT_EQ(*Snapshot.GetDefaultVertexElements(), Custom);
	EXPECT_NE(*Snapshot.GetDefaultVertexElements(), *Fixed);
	Custom[0].Stride += 4;
	EXPECT_NE(*Snapshot.GetDefaultVertexElements(), Custom);
	const auto Position = Snapshot.GetVertexElements(EVertexInputStreamType::PositionOnly);
	ASSERT_TRUE(Position);
	EXPECT_EQ((*Position)[0], (*Fixed)[0]); // Default overrides do not change reduced streams.
	EXPECT_FALSE(Snapshot.GetVertexElements(EVertexInputStreamType::Count));
	FVertexDeclarationElementList Reused = *Fixed;
	Local->GetType().GetPSOPrecacheVertexFetchElements(EVertexInputStreamType::Count, Reused);
	EXPECT_TRUE(std::ranges::all_of(Reused, [](const auto& Element) { return Element.Type == EVertexElementType::None; }));
}

TEST(FPSOPrecacheTests, DefaultLayoutIsResolvedOnceAndSharedByCopies)
{
	using namespace Durin;
	static int Calls;
	static const FVertexFactoryType Counted("PrecacheCountedFixture", EVertexFactoryFlags::SupportsPSOPrecaching,
		+[](EVertexInputStreamType Stream, FVertexDeclarationElementList& Elements) {
			++Calls;
			FLocalVertexFactory::GetPSOPrecacheVertexFetchElements(Stream, Elements);
		});
	Calls = 0;
	const FPSOPrecacheVertexFactoryData Snapshot(&Counted);
	const auto Copy = Snapshot;
	ASSERT_TRUE(Snapshot.GetDefaultVertexElements());
	EXPECT_EQ(Copy.GetVertexElements(EVertexInputStreamType::Default), Snapshot.GetDefaultVertexElements());
	EXPECT_EQ(FPSOPrecacheVertexFactoryData(&Counted, *Snapshot.GetDefaultVertexElements()), Copy);
	EXPECT_EQ(Calls, 1);
}

TEST(FPSOPrecacheTests, VertexFactoryPrecacheRejectsUnsupportedMissingAndMalformedLayouts)
{
	using namespace Durin;
	static const FVertexFactoryType Legacy("PrecacheLegacyFixture");
	static const FVertexFactoryType ExplicitOnly("PrecacheExplicitFixture", EVertexFactoryFlags::SupportsPSOPrecaching);
	static const FVertexFactoryType Manual("PrecacheManualFixture",
		EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsManualVertexFetch,
		+[](EVertexInputStreamType, FVertexDeclarationElementList& Elements) { Elements = {}; });
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData{}.GetDefaultVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&Legacy).GetDefaultVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&ExplicitOnly).GetDefaultVertexElements());
	FVertexDeclarationElementList Elements{};
	Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 16);
	EXPECT_TRUE(FPSOPrecacheVertexFactoryData(&ExplicitOnly, Elements).GetDefaultVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&Legacy, Elements).GetDefaultVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&ExplicitOnly, Elements).GetVertexElements(EVertexInputStreamType::PositionOnly));
	EXPECT_TRUE(FPSOPrecacheVertexFactoryData(&Manual).GetDefaultVertexElements());
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&Manual).GetVertexElements(EVertexInputStreamType::PositionAndNormalOnly));
	EXPECT_FALSE(FPSOPrecacheVertexFactoryData(&ExplicitOnly, {}).GetDefaultVertexElements());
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
		const auto Result = FPSOPrecacheVertexFactoryData(&ExplicitOnly, Invalid).GetDefaultVertexElements();
		ASSERT_FALSE(Result);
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
    const auto Shadow = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    const auto Plan = Shadow->GetPSOPrecacheVariants(Config, Params);
    ASSERT_EQ(Plan.size(), 2u);
    for (const auto& Entry : Plan) {
        EXPECT_TRUE(Entry.bRequired);
        EXPECT_FALSE(Entry.Raster.bWireframe);
        const auto State = MakeMeshPipelineState(Properties, Entry.Raster);
        const auto Draw = Shadow->DescribeMeshDraw(
            MakeMeshPipelineState(Properties, {true, Entry.Raster.bReverseCulling, false}),
            Params.Topology);
        const auto Precache = Shadow->DescribeMeshDraw(State, Params.Topology);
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
    const auto Shadow = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    const auto Forward = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
    const auto GBuffer = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
    EXPECT_FALSE(Shadow->SupportsVertexFactory(NoShadow));
    EXPECT_TRUE(Forward->SupportsVertexFactory(NoShadow));
    const FLimitedFactory NoReceiver(*Local, MaterialMeshPassForward);
    EXPECT_FALSE(Forward->SupportsVertexFactory(NoReceiver));
    EXPECT_TRUE(GBuffer->SupportsVertexFactory(NoReceiver));
    EXPECT_TRUE(Shadow->SupportsVertexFactory(NoReceiver));
    const FLimitedFactory NoGBuffer(*Local, MaterialMeshPassGBuffer);
    EXPECT_FALSE(GBuffer->SupportsVertexFactory(NoGBuffer));
    EXPECT_TRUE(Forward->SupportsVertexFactory(NoGBuffer));
    EXPECT_FALSE(GBuffer->IsMeshRelevant(FMaterialStaticProperties{}, FPrimitiveRenderParticipation{}, false));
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
		std::vector<Tasks::FTask> CompileEvents;

		auto SetUp() -> void override
		{
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			Material->CacheResourceShadersForRendering(BaseParams.FeatureLevel, EMaterialShaderPrecompileMode::Synchronous);
			auto Params = FMaterialPSOPrecacheParams::FromMaterial(*Material, BaseParams.FeatureLevel);
			ASSERT_TRUE(Params);
			BaseParams = std::move(*Params);
			BaseParams.VertexFactoryData = FPSOPrecacheVertexFactoryData(StaticMeshFactory());
			// This fixture exercises compute retention without requesting mesh draws.
			BaseParams.PrecachePSOParams.Participation = {false, false};
			BaseParams.PreparationConfig.Version = 1;
			BaseParams.PreparationConfig.FeatureLevel = BaseParams.FeatureLevel;
		}
	};
}

TEST_F(FMaterialPSOPrecacheTests, SharedNativeCompilationRetainsEachMaterialRequestUntilClose)
{
	FMaterialPSOTestPipelines Pipelines;
	const auto Native = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	const auto First = Manager.PrecachePSOs(BaseParams, CompileEvents);
	ASSERT_NE(First, 0u);
	std::vector<Tasks::FTask> PeerEvents;
	EXPECT_EQ(Manager.PrecachePSOs(BaseParams, PeerEvents), First);
	ASSERT_EQ(CompileEvents.size(), 1u);
	ASSERT_EQ(PeerEvents.size(), 1u);
	EXPECT_EQ(CompileEvents.front().GetTaskId(), Native.AsyncCompileEvent.GetTaskId());
	EXPECT_EQ(PeerEvents.front().GetTaskId(), Native.AsyncCompileEvent.GetTaskId());
	auto Other = BaseParams;
	Other.PrecachePSOParams.bWireframe = true;
	EXPECT_NE(Manager.PrecachePSOs(Other, CompileEvents), First);
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 2u);
	Manager.Close();
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 0u);
	EXPECT_FALSE(PeerEvents.front().IsCompleted());
	Pipelines.Release();
	EXPECT_TRUE(Tasks::Wait(PeerEvents, 5.0));
}

TEST_F(FMaterialPSOPrecacheTests, NativeFailureSettlesSharedWaitWithoutRetry)
{
	FMaterialPSOTestPipelines Pipelines(true);
	const auto Native = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	const auto First = Manager.PrecachePSOs(BaseParams, CompileEvents);
	ASSERT_EQ(CompileEvents.size(), 1u);
	Pipelines.Release();
	ASSERT_TRUE(Tasks::Wait(CompileEvents, 5.0));
	EXPECT_EQ(Native.GetState(), ERHIPipelineState::Failed);
	CompileEvents.clear();
	EXPECT_EQ(Manager.PrecachePSOs(BaseParams, CompileEvents), First);
	EXPECT_TRUE(CompileEvents.empty());
}

TEST_F(FMaterialPSOPrecacheTests, EquivalentRequestsReuseCoverageAcrossManyVertexLayouts)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	auto First = Manager.PrecachePSOs(BaseParams, CompileEvents);
	ASSERT_TRUE(First != 0);
	for (uint16 Index = 0; Index < 600; ++Index)
	{
		auto Other = BaseParams;
		FVertexDeclarationElementList Layout{};
		Layout[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, uint16(64 + Index));
		Other.VertexFactoryData = {StaticMeshFactory(), Layout};
		auto Request = Manager.PrecachePSOs(Other, CompileEvents);
		EXPECT_TRUE(Request != 0);
		EXPECT_NE(First, Request);
		auto Peer = Manager.PrecachePSOs(BaseParams, CompileEvents);
		EXPECT_EQ(Peer, First);
	}
	auto Explicit = BaseParams;
	Explicit.VertexFactoryData = {StaticMeshFactory(), *BaseParams.VertexFactoryData.GetDefaultVertexElements()};
	EXPECT_EQ(Manager.PrecachePSOs(Explicit, CompileEvents), First);
	auto Changed = BaseParams;
	Changed.PreparationConfig.Settings.bHitProxy = !Changed.PreparationConfig.Settings.bHitProxy;
	EXPECT_NE(Manager.PrecachePSOs(Changed, CompileEvents), First);
	EXPECT_TRUE(CompileEvents.empty());
	Manager.Invalidate();
	EXPECT_NE(Manager.PrecachePSOs(BaseParams, CompileEvents), First);
}

TEST_F(FMaterialPSOPrecacheTests, MaterialReplacementReleasesRetainedPipeline)
{
	FMaterialPSOTestPipelines Pipelines;
	const auto Native = Pipelines.Request(true);
	FScopedMaterialPSORequests Scope;
	ASSERT_NE(Manager.PrecachePSOs(BaseParams, CompileEvents), 0u);
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	ASSERT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 1u);
	auto Properties = Material->GetStaticProperties();
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount, 0u);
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
	Params->PrecachePSOParams = BaseParams.PrecachePSOParams;
	Params->PreparationConfig = BaseParams.PreparationConfig;
	ASSERT_EQ(Params->Material->GetGameThreadShaderMap(), BaseParams.Material->GetGameThreadShaderMap());

	FMaterialPSOTestPipelines Pipelines;
	auto Native = Pipelines.Request(true);
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	FScopedMaterialPSORequests Scope;
	const auto Parent = Manager.PrecachePSOs(BaseParams, CompileEvents);
	const auto Override = Manager.PrecachePSOs(*Params, CompileEvents);
	ASSERT_TRUE(Parent != 0 && Override != 0);
	EXPECT_NE(Parent, Override);
	EXPECT_EQ(Count(), 2u);
	ASSERT_TRUE(Child->SetPropertyOverrides({}));
	EXPECT_EQ(Count(), 1u);
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	ASSERT_TRUE(Tasks::Wait(CompileEvents, 5.0));
	EXPECT_EQ(Manager.PrecachePSOs(BaseParams, CompileEvents), Parent);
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
	ASSERT_NE(Manager.PrecachePSOs(BaseParams, CompileEvents), 0u);
	ASSERT_EQ(CompileEvents.size(), 1u);
	EXPECT_FALSE(CompileEvents.front().IsCompleted());
	EXPECT_EQ(BaseParams.Material.use_count(), Owners);
	const auto Count = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID)->RetainCount; };
	ASSERT_EQ(Count(), 1u);

	// Keep the resource alive like a queued proxy update while its asset goes away.
	auto* Asset = Material.Get();
	Material.Reset();
	MarkObjectHierarchyAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(BaseParams.Material->GetGameThreadShaderMap());
	EXPECT_FALSE(Manager.PrecachePSOs(BaseParams, CompileEvents));
	EXPECT_EQ(Count(), 0u);
	BaseParams.Material.reset();
	Pipelines.Release();
	ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
	EXPECT_EQ(Count(), 0u);
}

TEST_F(FMaterialPSOPrecacheTests, ClosedManagerRejectsWorkAndLateMaterialDetachIsSilent)
{
	using namespace Durin;
	FScopedMaterialPSORequests Scope;
	auto Old = Manager.PrecachePSOs(BaseParams, CompileEvents);
	ASSERT_TRUE(Old != 0);
	Manager.Close();
	EXPECT_FALSE(Manager.PrecachePSOs(BaseParams, CompileEvents));
	auto* Asset = Material.Get();
	Material.Reset();
	MarkObjectHierarchyAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(BaseParams.Material->GetGameThreadShaderMap());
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
    Low->PrecachePSOParams = High.PrecachePSOParams;
    Low->PreparationConfig.Version = 1;
    Low->PreparationConfig.FeatureLevel = Level;
    auto HighRequest = Manager.PrecachePSOs(High, CompileEvents);
    auto LowRequest = Manager.PrecachePSOs(*Low, CompileEvents);
    ASSERT_TRUE(HighRequest != 0);
    ASSERT_TRUE(LowRequest != 0);
    EXPECT_NE(HighRequest, LowRequest);
    EXPECT_EQ(Manager.PrecachePSOs(High, CompileEvents), HighRequest);
    EXPECT_EQ(Manager.PrecachePSOs(*Low, CompileEvents), LowRequest);
    auto Invalid = High;
    Invalid.FeatureLevel = static_cast<ERHIFeatureLevel>(255);
    EXPECT_FALSE(Manager.PrecachePSOs(Invalid, CompileEvents));
}

TEST_F(FMaterialPSOPrecacheTests, ComponentPriorityBoostReachesSharedMaterialCollectionAndNativeWork)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	FScopedMaterialPSORequests Scope;
	auto Native = Pipelines.Request(true);
	const auto First = Manager.PrecachePSOs(BaseParams, CompileEvents);
	auto Params = BaseParams; Params.PrecachePSOParams.bWireframe = true;
	const auto Urgent = Manager.PrecachePSOs(Params, CompileEvents);
	std::vector<Tasks::FTask> Shared;
	const auto Peer = Manager.PrecachePSOs(Params, Shared);
	ASSERT_EQ(Peer, Urgent);
	ASSERT_NE(First, Urgent);
	TStrongObjectPtr<DStaticMeshComponent> Owner(NewObject<DStaticMeshComponent>());
	auto& Component = Owner->GetPSOPrecacheComponentData();
	Component.SetRequests({First, Urgent}, CompileEvents, Owner.Get());
	EXPECT_TRUE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::High));
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->ActivePriority, EPSOPrecachePriority::High);
	EXPECT_TRUE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest));
	EXPECT_TRUE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::High));
	Manager.BoostPriority(std::array{Peer}, EPSOPrecachePriority::Low);
	EXPECT_EQ(PipelineStateCache::GetPrecacheStatus(Native.RequestID)->ActivePriority, EPSOPrecachePriority::Highest);
	Component.Reset();
	EXPECT_FALSE(Component.IsPSOPrecaching());
	ASSERT_EQ(Shared.size(), 1u);
	EXPECT_FALSE(Shared.front().IsCompleted());
	Pipelines.Release();
	ASSERT_TRUE(Tasks::Wait(Shared, 5.0));
	Shared.clear();
	EXPECT_EQ(Manager.PrecachePSOs(Params, Shared), Urgent);
	EXPECT_TRUE(Shared.empty());
	ProcessThreadUntilIdle();
	EXPECT_FALSE(Component.IsPSOPrecacheCalled());
}

TEST_F(FMaterialPSOPrecacheTests, PreparationConfigRejectsStaleBoostsBeforeResourceRetirement)
{
	FMaterialPSOTestPipelines Pipelines;
	const auto Native = Pipelines.Request(true);
	const auto Status = [&] { return PipelineStateCache::GetPrecacheStatus(Native.RequestID).value(); };
	FScopedMaterialPSORequests Scope;
	auto Params = BaseParams;
	const auto Old = Manager.PrecachePSOs(Params, CompileEvents);
	ASSERT_NE(Old, 0u);
	Params.PreparationConfig.Version = 0;
	EXPECT_FALSE(Manager.PrecachePSOs(Params, CompileEvents));
	Manager.SetPreparationConfigVersion(2);
	EXPECT_FALSE(Manager.PrecachePSOs(BaseParams, CompileEvents));
	Manager.BoostPriority(std::array{Old}, EPSOPrecachePriority::Highest);
	EXPECT_EQ(Status().ActivePriority, EPSOPrecachePriority::Medium);
	Params.PreparationConfig.Version = 2;
	const auto Current = Manager.PrecachePSOs(Params, CompileEvents);
	ASSERT_NE(Current, 0u);
	EXPECT_NE(Current, Old);
	EXPECT_EQ(Status().RetainCount, 2u);
	Manager.InvalidateOutdatedPreparationConfigs();
	EXPECT_EQ(Status().RetainCount, 1u);
	EXPECT_EQ(Manager.PrecachePSOs(Params, CompileEvents), Current);
	Manager.BoostPriority(std::array{Current}, EPSOPrecachePriority::Highest);
	EXPECT_EQ(Status().ActivePriority, EPSOPrecachePriority::Highest);
}

#if PSO_PRECACHING_VALIDATE
TEST_F(FMaterialPSOPrecacheTests, NativeCompletionAndValidationWithdrawalFollowSharedWork)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(true);
    const auto Data = Pipelines.Describe(Native);
    FScopedMaterialPSORequests Scope;
    auto Request = Manager.PrecachePSOs(BaseParams, CompileEvents);
    ASSERT_NE(Request, 0u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Pipelines.Release(); ASSERT_EQ(Native.Wait(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    Native = {};
    ASSERT_TRUE(Tasks::Wait(CompileEvents, 5.0));
    CompileEvents.clear();
    EXPECT_EQ(Manager.PrecachePSOs(BaseParams, CompileEvents), Request);
    EXPECT_TRUE(CompileEvents.empty());
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    // Outcome observation retains readiness independently of the native object.
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready.Wait(), ERHIPipelineState::Ready);
    auto A = Track(Pipelines.Describe(Ready)), B = Track(Pipelines.Describe(Ready));
    Withdraw(A);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::TooLate);
    Observe(B, Ready.Observation);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::Hit);
}

#endif
#endif
