#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Materials/MaterialProxyTestAccess.h"
#include "Tasks/TaskScheduler.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "RenderPipelineCreation.h"
#include "RenderResourcePreparation.h"
#include "DynamicRHI.h"
#include "PipelineStateCache.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	class FMaterialPSOTestRHI final : public FDynamicRHI
	{
	public:
		FMaterialPSOTestRHI(const FRHICapabilities& Caps, FRHIPipelineCompileBackend Backend)
		{
			InitializePipelineStateCache(Caps, std::move(Backend));
			Previous = std::exchange(GDynamicRHI, this);
		}
		~FMaterialPSOTestRHI() override { GDynamicRHI = Previous; }
		auto Init(const FRHIInitializationContext&) -> void override {}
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

	class FMaterialPSOTestPipelines
	{
	public:
		explicit FMaterialPSOTestPipelines(bool FailNative = false) : Released(Gate.get_future().share())
		{
			using namespace Durin;
			OwnsScheduler = !IsTaskSchedulerRunning();
			if (OwnsScheduler) require(InitializeTaskScheduler(1));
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
			RHI = std::make_unique<FMaterialPSOTestRHI>(Caps, std::move(Backend));
			Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		}
		~FMaterialPSOTestPipelines()
		{
			Release(); RHI.reset(); Shader = nullptr;
			if (OwnsScheduler) Durin::ShutdownTaskScheduler();
			Durin::RHIFlushDeferredResources();
		}
		auto CancelQueuedRequest() -> Durin::FRHIPipelineStateObservation
		{
			auto Gated = Request(true);
			auto Queued = Request(false);
			auto Closing = std::async(std::launch::async, [this] { RHI->RHIGetPipelineStateCache()->Shutdown(); });
			EXPECT_EQ(Queued->Wait(), Durin::ERHIPipelineState::Canceled);
			Release();
			Closing.get();
			return Queued->GetStateObservation();
		}
		auto Release() -> void { if (!GateReleased) { GateReleased = true; Gate.set_value(); } }
		auto TryRequestSlot(uint32 Slot) -> std::shared_ptr<Durin::FComputePipelineState>
		{
			using namespace Durin;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, Slot, ERHIBindingType::UniformBuffer);
			auto Result = RHI->RHIGetPipelineStateCache()->GetCompute(Input, "slot");
			if (Result) Descriptions.insert_or_assign(Result.get(), FPSOPrecacheData(Input));
			return Result;
		}
		auto Request(bool Gated) -> std::shared_ptr<Durin::FPipelineState>
		{
			using namespace Durin;
			FComputePipelineStateInitializer Input;
			Input.ComputeShader = Shader;
			Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, Gated ? 8u : 4u});
			const auto Result = RHI->RHIGetPipelineStateCache()->GetCompute(Input, Gated ? "gated" : "ready");
			require(Result);
			Descriptions.insert_or_assign(Result.get(), FPSOPrecacheData(Input));
			return Result;
		}
		auto Describe(const std::shared_ptr<Durin::FPipelineState>& Pipeline, bool Required = true)
			-> Durin::FPSOPrecacheData
		{
			auto Data = Descriptions.at(Pipeline.get()); Data.bRequired = Required; return Data;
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
		auto Close() -> void { RHI->RHIGetPipelineStateCache()->Shutdown(); }

	private:
		std::unordered_map<const Durin::FPipelineState*, Durin::FPSOPrecacheData> Descriptions;
		std::promise<void> Gate;
		std::shared_future<void> Released;
		bool GateReleased = false, OwnsScheduler = false;
		std::unique_ptr<FMaterialPSOTestRHI> RHI;
		Durin::FShaderRHIRef Shader;
	};

	auto UnexpectedCollection(const FMaterialPSOPrecacheParams&, std::shared_ptr<FMaterialPSOCollectionResources>&,
		FPSOPrecacheDataArray&) -> FPSOCollectorResult
	{
		ADD_FAILURE() << "A completed collection was requested again";
		return {EPSOCollectorPreparation::Failed};
	}

	auto MaterialPSOTestParams() -> Durin::FMaterialPSOPrecacheParams
	{
		using namespace Durin;
		const auto Factory = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
		require(Factory != nullptr);
		static const auto Resource = FMaterialProxyTestAccess::MakePSOResource(ERHIFeatureLevel::SM5, std::make_shared<FMaterialShaderMap>());
		FMaterialPSOPrecacheParams Params;
		Params.Material = Resource;
		Params.VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
		return Params;
	}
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
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(false);
    auto Data = Pipelines.Describe(Native, false);
    EXPECT_EQ(Data.GetType(), FPSOPrecacheData::EType::Compute);
    EXPECT_FALSE(Data.bRequired);
    Data.Priority = EPSOPrecachePriority::Highest;
    EXPECT_TRUE(Data.IsValid());
    Data.SetGraphicsInitializer({});
    EXPECT_FALSE(Data.IsValid());
    Data.SetComputeInitializer({});
    EXPECT_FALSE(Data.IsValid());
    Data.SetComputeInitializer(Pipelines.Describe(Native).GetComputeInitializer());
    Data.Priority = EPSOPrecachePriority::NotSet;
    EXPECT_FALSE(Data.IsValid());
}

TEST(FPSOPrecacheTests, MaterialPSOInitializerValidationAndInvalidationPrecedePublication)
{
    using namespace Durin;
    FMaterialPSORequestManager Invalid;
    auto Request = Invalid.PrecachePSOs(MaterialPSOTestParams());
    Invalid.Pump([](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items.emplace_back();
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Request.GetDiagnostic(), "Invalid PSO precache initializer or priority.");
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    EXPECT_FALSE(Request.GetProgress().bRequiredReady);

    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false);
    ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    FMaterialPSORequestManager Retiring;
    Request = Retiring.PrecachePSOs(MaterialPSOTestParams());
    Retiring.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Retiring.Invalidate();
        Items = {Pipelines.Describe(Ready)};
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
    EXPECT_FALSE(Request.GetProgress().bRequiredReady);
}

TEST(FPSOPrecacheTests, MaterialPSONotificationsAreOwnerDirectedAndReentrant)
{
    using namespace Durin;
    FMaterialPSORequestManager Manager;
    auto First = Manager.PrecachePSOs(MaterialPSOTestParams());
    auto Second = Manager.PrecachePSOs(MaterialPSOTestParams());
    ASSERT_EQ(First.GetValue(), Second.GetValue());
    uint32 FirstChanges = 0, SecondChanges = 0;
    auto A = First.Subscribe([&] { ++FirstChanges; (void)Manager.GetPendingRequestCount(); });
    auto B = Second.Subscribe([&] { ++SecondChanges; (void)Manager.GetPendingRequestCount(); });
    EXPECT_EQ(FirstChanges, 1u); EXPECT_EQ(SecondChanges, 1u);
    First.Cancel();
    EXPECT_EQ(FirstChanges, 2u); EXPECT_EQ(SecondChanges, 1u);
    EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Canceled);
    EXPECT_EQ(Second.GetProgress().State, EMaterialPSOPrecacheState::Pending);
    First.Cancel();
    EXPECT_EQ(SecondChanges, 1u);
    Manager.Invalidate();
    EXPECT_EQ(SecondChanges, 2u);
    EXPECT_EQ(Second.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST(FPSOPrecacheTests, ComponentPSONotificationsIgnoreReplacedAndDestroyedJobSets)
{
    using namespace Durin;
    FMaterialPSORequestManager Manager;
    auto First = Manager.PrecachePSOs(MaterialPSOTestParams());
    auto Params = MaterialPSOTestParams(); Params.PrecachePSOParams.bWireframe = true;
    auto Second = Manager.PrecachePSOs(Params);
    FPSOPrecacheComponentData Component;
    uint32 OldChanges = 0, NewChanges = 0, DestroyedChanges = 0;
    Component.SetMaterialPSOPrecacheData({First}, {}, [&] { ++OldChanges; });
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    const auto OldBefore = OldChanges;
    std::thread CancelOld([&] { First.Cancel(); }); CancelOld.join();
    Component.Reset();
    Component.SetMaterialPSOPrecacheData({Second}, {}, [&] { ++NewChanges; });
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    EXPECT_EQ(OldChanges, OldBefore);
    EXPECT_EQ(NewChanges, 1u);
    {
        FPSOPrecacheComponentData Destroyed;
        Destroyed.SetMaterialPSOPrecacheData({Second}, {}, [&] { ++DestroyedChanges; });
        FPSOPrecacheComponentData::DispatchOwnerNotifications();
        std::thread CancelCurrent([&] { Second.Cancel(); }); CancelCurrent.join();
    }
    const auto BeforeDestroyDispatch = DestroyedChanges;
    FPSOPrecacheComponentData::DispatchOwnerNotifications();
    EXPECT_EQ(DestroyedChanges, BeforeDestroyDispatch);
    EXPECT_EQ(NewChanges, 2u);
}

TEST(FPSOPrecacheTests, MaterialPSORequestsShareWorkWithoutSharingCancellation)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false);
	ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
	FMaterialPSORequestManager Manager;
	auto First = Manager.PrecachePSOs(MaterialPSOTestParams());
	auto Params = MaterialPSOTestParams();
	Params.VertexFactoryData.CustomDefaultVertexElements = *Params.VertexFactoryData.GetVertexElements();
	auto Peer = Manager.PrecachePSOs(Params);
	ASSERT_NE(First.GetValue(), 0u);
	EXPECT_EQ(First.GetValue(), Peer.GetValue());
	First.Cancel();
	EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Canceled);
	uint32 Collections = 0;
	Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
		++Collections;
		Items.push_back(Pipelines.Describe(Ready, true));
		return {EPSOCollectorPreparation::Ready};
	});
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.Invalidate();
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_NE(Manager.PrecachePSOs(Params).GetValue(), Peer.GetValue());
	Manager.Close();
	EXPECT_EQ(Manager.PrecachePSOs(Params).GetValue(), 0u);
}

TEST(FPSOPrecacheTests, ComponentPSOSetsWaitOnlyForRequiredWorkAndIgnoreLateBatches)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false);
	ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
	auto Required = Pipelines.Request(true);
	FMaterialPSORequestManager Manager;
	auto First = Manager.PrecachePSOs(MaterialPSOTestParams());
	Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
		Items = {Pipelines.Describe(Ready, false), Pipelines.Describe(Required)};
		return {EPSOCollectorPreparation::Ready};
	});
	const auto Waiting = First.GetProgress();
	EXPECT_EQ(Waiting.Pipelines, 2u);
	EXPECT_EQ(Waiting.Pending, 1u);
	EXPECT_EQ(Waiting.State, EMaterialPSOPrecacheState::Pending);
	Pipelines.Release();
	ASSERT_EQ(Required->Wait(), ERHIPipelineState::Ready);
	Manager.Pump(UnexpectedCollection);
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
	auto Params = MaterialPSOTestParams(); Params.PrecachePSOParams.bReversedZ = true;
	auto New = Manager.PrecachePSOs(Params);
	Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready, true)};
        return {EPSOCollectorPreparation::Ready}; });
	Component.SetMaterialPSOPrecacheData({New}, [&] { ++NewCallbacks; });
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Ready);
	EXPECT_EQ(NewCallbacks, 1u);
	Component.Poll(); EXPECT_EQ(NewCallbacks, 1u);
	Manager.Pump(UnexpectedCollection);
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

TEST(FPSOPrecacheTests, TerminalCollectorStatusDeterminesRequestOutcome)
{
	using namespace Durin;
	using EStatus = EPSOCollectorPreparation;
	for (const auto& Query : {FPSOCollectorResult{EStatus::Canceled},
		FPSOCollectorResult{EStatus::Failed, "Material shader lookup failed."},
		FPSOCollectorResult{EStatus::Failed, ""}})
	{
		FMaterialPSORequestManager Manager;
		const auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
		Manager.Pump([&](const auto&, auto&, auto&) {
			return Query;
		});
		const bool Canceled = Query.Status == EStatus::Canceled;
		EXPECT_EQ(Request.GetProgress().State, Canceled ? EMaterialPSOPrecacheState::Canceled : EMaterialPSOPrecacheState::Failed);
		EXPECT_EQ(Request.GetDiagnostic(), Query.Error);
		EXPECT_FALSE(Request.GetProgress().bRequiredReady);
		EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
		if (Canceled) {
			EXPECT_FALSE(Request.IsCurrent());
			EXPECT_NE(Manager.PrecachePSOs(MaterialPSOTestParams()).GetValue(), Request.GetValue());
		}
	}
}

TEST(FPSOPrecacheTests, MaterialPSOFailuresRemainObservableAndRequestsHaveNoAggregateCountLimit)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
	FMaterialPSORequestManager Manager;
	auto Failure = Manager.PrecachePSOs(MaterialPSOTestParams());
	Manager.Pump([](const auto&, auto&, auto&) -> FPSOCollectorResult { return {EPSOCollectorPreparation::Failed, "fixture collection failure"}; });
	EXPECT_EQ(Failure.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_FALSE(Failure.GetProgress().bRequiredReady);
	EXPECT_EQ(Failure.GetDiagnostic(), "fixture collection failure");
	FPSOPrecacheComponentData Component;
	Component.SetMaterialPSOPrecacheData({Failure});
	EXPECT_EQ(Component.Poll(), EMaterialPSOPrecacheState::Failed);
	EXPECT_FALSE(Component.IsReadyForProxyCreation());
	Manager.Invalidate();
	std::vector<FMaterialPSOPrecacheRequestID> Requests;
	for (size_t Index = 0; Index < 512; ++Index)
	{
		auto Params = MaterialPSOTestParams();
		FVertexDeclarationElementList Elements{};
		Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, uint16(16 + Index));
		Params.VertexFactoryData.CustomDefaultVertexElements = Elements;
		Requests.push_back(Manager.PrecachePSOs(Params));
		ASSERT_NE(Requests.back().GetValue(), 0u);
	}
	EXPECT_NE(Manager.PrecachePSOs(MaterialPSOTestParams()).GetValue(), 0u);
	uint32 Collections = 0;
	for (size_t Pump = 0; Pump < 64; ++Pump)
		Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pipelines.Describe(Ready, true)};
        return {EPSOCollectorPreparation::Ready};
		});
	EXPECT_EQ(Collections, 512u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	for (const auto& Request : Requests) EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	// Retaining all completed observations neither occupies active capacity nor
	// causes their collectors to run on later frames.
	Manager.Pump(UnexpectedCollection);
	Requests.clear();
	Manager.Pump(UnexpectedCollection);
	EXPECT_NE(Manager.PrecachePSOs(MaterialPSOTestParams()).GetValue(), 0u);
	Manager.Close();
}

TEST(FPSOPrecacheTests, MaterialPSOCompletionReleasesPipelinesAndResourcesButKeepsSharedStatus)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
	std::weak_ptr<FPipelineState> WeakPipeline = Ready;

	FMaterialPSORequestManager Manager;
	auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
	Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready, true)};
        return {EPSOCollectorPreparation::Ready};
	});
	Ready.reset();
	EXPECT_TRUE(WeakPipeline.expired());
	EXPECT_EQ(Request.GetProgress().Pipelines, 1u);
	EXPECT_TRUE(Request.GetProgress().bRequiredReady);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
	const auto Peer = Manager.PrecachePSOs(MaterialPSOTestParams());
	EXPECT_EQ(Peer.GetValue(), Request.GetValue());
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.Invalidate();
	EXPECT_EQ(Peer.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST(FPSOPrecacheTests, CompletedCollectionDoesNotOccupySlotsDuringNativeCompilation)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Gated = Pipelines.Request(true);
	FMaterialPSORequestManager Manager;
	std::vector<FMaterialPSOPrecacheRequestID> Requests;
	for (uint32 Index = 0; Index < 24; ++Index)
	{
		auto Params = MaterialPSOTestParams(); Params.PreparationConfig.Version = Index;
		Requests.push_back(Manager.PrecachePSOs(Params));
	}
	uint32 Collections = 0;
	auto Collect = [&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pipelines.Describe(Gated, true)};
        return {EPSOCollectorPreparation::Ready};
	};
	for (uint32 Frame = 0; Frame < 5; ++Frame) Manager.Pump(Collect);
	EXPECT_EQ(Collections, 24u);
	Pipelines.Release(); ASSERT_EQ(Gated->Wait(), ERHIPipelineState::Ready);
	for (uint32 Frame = 0; Frame < 4; ++Frame) Manager.Pump(Collect);
	EXPECT_EQ(Collections, 24u);
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
}

TEST(FPSOPrecacheTests, MaterialPSOAcceptsWorkBeyondFormerNativeQueueCapacity)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	auto Gated = Pipelines.Request(true);
	std::vector<std::shared_ptr<FComputePipelineState>> Occupied;
	for (uint32 Slot = 0; Slot < 254; ++Slot)
	{
		auto Result = Pipelines.TryRequestSlot(Slot); ASSERT_TRUE(Result);
		Occupied.push_back(Result);
	}
	FMaterialPSORequestManager Manager;
	auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
	uint32 Collections = 0;
	auto Collect = [&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        ++Collections;
        Items = {Pipelines.DescribeSlot(254), Pipelines.DescribeSlot(255)};
        return {EPSOCollectorPreparation::Ready};
	};
	Manager.Pump(Collect); Manager.Pump(Collect);
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Request.GetProgress().Pipelines, 2u);
	EXPECT_GE(Request.GetProgress().Pending, 1u);
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Pending);
	Pipelines.Release(); ASSERT_EQ(Gated->Wait(), ERHIPipelineState::Ready);
	for (auto& Pipeline : Occupied) ASSERT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);

	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (Request.GetProgress().State == EMaterialPSOPrecacheState::Pending && std::chrono::steady_clock::now() < Deadline)
	{
		Manager.Pump(Collect); std::this_thread::yield();
	}
	EXPECT_EQ(Collections, 1u);
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);

}

TEST(FPSOPrecacheTests, MaterialPSOFailureSurvivesObserverCancellation)
{
    using namespace Durin;
    const auto Request = FMaterialPSOPrecacheRequestID::Rejected("failed collection");
    Request.Cancel();
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    EXPECT_EQ(Request.GetDiagnostic(), "failed collection");
}

TEST(FPSOPrecacheTests, ClearingAcceptedProgramReleasesAllSharedRequestsBeforeNotification)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	auto Params = MaterialPSOTestParams();
	auto Resource = FMaterialProxyTestAccess::MakePSOResource(Params.FeatureLevel, std::make_shared<FMaterialShaderMap>());
	Params.Material = Resource;
	auto First = Manager.PrecachePSOs(Params);
	auto Peer = Manager.PrecachePSOs(Params);
	Params.PrecachePSOParams.bReversedZ = !Params.PrecachePSOParams.bReversedZ;
	auto Other = Manager.PrecachePSOs(Params);
	ASSERT_NE(Other.GetValue(), First.GetValue());
	Manager.Pump([](const auto&, auto&, auto&) -> FPSOCollectorResult { return {EPSOCollectorPreparation::Ready}; });
	ASSERT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	uint32 Releases = 0;
	auto Subscription = Peer.Subscribe([&] {
		if (Peer.IsCurrent()) return;
		++Releases;
		EXPECT_FALSE(First.IsCurrent());
		EXPECT_FALSE(Other.IsCurrent());
		EXPECT_FALSE(Manager.PrecachePSOs(Params).IsValid());
	});
	FMaterialProxyTestAccess::ClearProgram(*Resource);
	EXPECT_EQ(Releases, 1u);
	EXPECT_EQ(Other.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST(FPSOPrecacheTests, DelayedCollectionRetainsOnlyCurrentMaterialResources)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	auto Params = MaterialPSOTestParams();
	auto Map = std::make_shared<FMaterialShaderMap>();
	auto Resource = FMaterialProxyTestAccess::MakePSOResource(Params.FeatureLevel, Map);
	Params.Material = Resource;
	const auto First = Manager.PrecachePSOs(Params);
	ASSERT_TRUE(First.IsValid());
	EXPECT_EQ(Manager.PrecachePSOs(Params).GetValue(), First.GetValue());
	Params.Material = FMaterialProxyTestAccess::MakePSOResource(Params.FeatureLevel, Map);
	const auto Other = Manager.PrecachePSOs(Params);
	ASSERT_NE(Other.GetValue(), First.GetValue());
	std::weak_ptr<const FMaterial> Retained = Params.Material;
	Params.Material.reset();
	Manager.Pump([](const auto&, auto&, auto&) -> FPSOCollectorResult { return {EPSOCollectorPreparation::Pending}; });
	EXPECT_FALSE(Retained.expired());
	FMaterialProxyTestAccess::ClearProgram(*Resource);
	EXPECT_FALSE(First.IsCurrent());
	uint32 Calls = 0;
	Manager.Pump([&](const auto& Input, auto&, auto&) -> FPSOCollectorResult {
		EXPECT_EQ(Input.Material, Retained.lock());
		++Calls;
		return {EPSOCollectorPreparation::Ready};
	});
	EXPECT_EQ(Calls, 1u);
	EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_TRUE(Retained.expired());
	EXPECT_FALSE(Other.IsCurrent());
	EXPECT_EQ(Manager.GetPendingRequestCount(), 0u);
}

TEST(FPSOPrecacheTests, LastCanceledObserverReleasesQueuedMaterialWithoutCollection)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	auto Params = MaterialPSOTestParams();
	Params.Material = FMaterialProxyTestAccess::MakePSOResource(Params.FeatureLevel, std::make_shared<FMaterialShaderMap>());
	std::weak_ptr<const FMaterial> Retained = Params.Material;
	auto Request = Manager.PrecachePSOs(std::move(Params));
	ASSERT_TRUE(Request.IsValid());
	Request.Cancel();
	Manager.Pump(UnexpectedCollection);
	EXPECT_TRUE(Retained.expired());
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Canceled);
}

TEST(FPSOPrecacheTests, InvalidationDuringCollectionDiscardsTheBatch)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
	Manager.Pump([&](const auto&, auto&, auto&) -> FPSOCollectorResult { Manager.Invalidate(); return {EPSOCollectorPreparation::Ready}; });
	EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_FALSE(Request.GetProgress().bRequiredReady);
}

TEST(FPSOPrecacheTests, ShadowPSORequirementsUseTheNormalizedDrawingState)
{
    using namespace Durin;
    using namespace Durin::RendererPrivate;
    auto Params = MaterialPSOTestParams();
    Params.PrecachePSOParams.Participation = {true, false};
    Params.PrecachePSOParams.bWireframe = true;
    Params.PrecachePSOParams.bReversedZ = true;
    FSceneRenderPreparationConfig Config;
    Config.bSupportsWireframe = false;
    const auto Plan = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth).GetPSOPrecacheVariants(Config, Params.PrecachePSOParams);
    ASSERT_EQ(Plan.size(), 2u);
    for (const auto& Entry : Plan) {
        EXPECT_TRUE(Entry.bRequired);
        EXPECT_FALSE(Entry.Raster.bWireframe);
        EXPECT_FALSE(Entry.Raster.bReversedZ);
        const auto State = MakeMeshPipelineState(Params.Material->GetEffectiveProperties(), Entry.Raster);
        const auto Draw = DescribeMeshPipeline(EMeshPipelinePass::ShadowDepth,
            MakeMeshPipelineState(Params.Material->GetEffectiveProperties(), {true, Entry.Raster.bReverseCulling, false, true}),
            Params.PrecachePSOParams.Topology);
        const auto Precache = DescribeMeshPipeline(EMeshPipelinePass::ShadowDepth, State, Params.PrecachePSOParams.Topology);
        EXPECT_EQ(Draw.Rasterizer, Precache.Rasterizer);
        EXPECT_EQ(Draw.Depth, Precache.Depth);
        EXPECT_EQ(Draw.RenderTargets, Precache.RenderTargets);
    }
}

TEST(FPSOPrecacheTests, OptionalPSOAdmissionFailuresDoNotWithholdRequiredPipelines)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false);
    ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        auto Optional = Pipelines.Describe(Ready, false);
        Optional.SetComputeInitializer({});
        Items = {Pipelines.Describe(Ready), Optional};
        return {EPSOCollectorPreparation::Ready};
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
    auto Params = MaterialPSOTestParams();
    const FLimitedFactory NoShadow(*Local, MaterialMeshPassShadow);
    EXPECT_FALSE(NoShadow.Supports(MaterialMeshPassShadow, {}));
    const auto& Shadow = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth);
    const auto& Forward = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
    const auto& GBuffer = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
    EXPECT_FALSE(Shadow.SupportsVertexFactory(NoShadow));
    EXPECT_TRUE(Forward.SupportsVertexFactory(NoShadow));
    const FLimitedFactory NoReceiver(*Local, MaterialMeshPassForward);
    EXPECT_FALSE(Forward.SupportsVertexFactory(NoReceiver));
    EXPECT_FALSE(GBuffer.SupportsVertexFactory(NoReceiver));
    EXPECT_TRUE(Shadow.SupportsVertexFactory(NoReceiver));
    const FLimitedFactory NoGBuffer(*Local, MaterialMeshPassGBuffer);
    EXPECT_FALSE(GBuffer.SupportsVertexFactory(NoGBuffer));
    EXPECT_TRUE(Forward.SupportsVertexFactory(NoGBuffer));
    EXPECT_FALSE(GBuffer.IsMeshRelevant(Params.Material->GetEffectiveProperties(), Params.PrecachePSOParams.Participation, false));
}

TEST(FPSOPrecacheTests, MaterialPSORequestsDoNotShareDifferentSceneFeatureLevels)
{
    using namespace Durin;
    FMaterialPSORequestManager Manager;
    auto High = MaterialPSOTestParams();
    High.FeatureLevel = ERHIFeatureLevel::SM5;
    auto Low = High;
    Low.FeatureLevel = ERHIFeatureLevel::ES3_1;
    Low.Material = FMaterialProxyTestAccess::MakePSOResource(Low.FeatureLevel, std::make_shared<FMaterialShaderMap>());
    auto HighRequest = Manager.PrecachePSOs(High);
    auto LowRequest = Manager.PrecachePSOs(Low);
    ASSERT_TRUE(HighRequest.IsValid());
    ASSERT_TRUE(LowRequest.IsValid());
    EXPECT_NE(HighRequest.GetValue(), LowRequest.GetValue());
    EXPECT_EQ(Manager.PrecachePSOs(High).GetValue(), HighRequest.GetValue());
    EXPECT_EQ(Manager.PrecachePSOs(Low).GetValue(), LowRequest.GetValue());
    auto Invalid = High;
    Invalid.FeatureLevel = static_cast<ERHIFeatureLevel>(255);
    EXPECT_FALSE(Manager.PrecachePSOs(Invalid).IsValid());
}
TEST(FPSOPrecacheTests, ComponentPriorityBoostReachesSharedMaterialCollectionAndNativeWork)
{
	using namespace Durin;
	FMaterialPSOTestPipelines Pipelines;
	FMaterialPSORequestManager Manager;
	auto Ordinary = Manager.PrecachePSOs(MaterialPSOTestParams());
	auto Params = MaterialPSOTestParams(); Params.PrecachePSOParams.bWireframe = true;
	auto Urgent = Manager.PrecachePSOs(Params);
	auto Peer = Manager.PrecachePSOs(Params);
	FPSOPrecacheComponentData Component;
	Component.SetMaterialPSOPrecacheData({Urgent});
	EXPECT_TRUE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest));
	Peer.BoostPriority(EPSOPrecachePriority::Low);
	EXPECT_EQ(Peer.GetPriority(), EPSOPrecachePriority::Highest);
	std::vector<bool> Order;
	auto Native = Pipelines.Request(true);
	Manager.Pump([&](const auto& Input, auto&, auto& Items) -> FPSOCollectorResult {
		Order.push_back(Input.PrecachePSOParams.bWireframe);
		Items.push_back(Pipelines.Describe(Native, true));
		return {EPSOCollectorPreparation::Ready};
	});
	EXPECT_EQ(Order, (std::vector<bool>{true, false}));
	EXPECT_EQ(Native->GetPriority(), EPSOPrecachePriority::Highest);
	EXPECT_FALSE(Component.IsReadyForProxyCreation());
	Pipelines.Release(); EXPECT_EQ(Native->Wait(), ERHIPipelineState::Ready);
	Manager.Pump(UnexpectedCollection);
	EXPECT_TRUE(Component.IsReadyForProxyCreation());
	EXPECT_FALSE(Component.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest));
}

TEST(FPSOPrecacheTests, PreparationConfigVersionInvalidatesReadyCoverageBeforeResourceRetirement)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	Manager.SetPreparationConfigVersion(1);
	auto Params = MaterialPSOTestParams();
	Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
	Params.PreparationConfig.Version = 1;
	auto Old = Manager.PrecachePSOs(Params);
	Manager.Pump([](const auto&, auto&, auto&) -> FPSOCollectorResult {
		return {EPSOCollectorPreparation::Ready};
	});
	ASSERT_TRUE(Old.GetProgress().bRequiredReady);
	EXPECT_EQ(Old.GetProgress().State, EMaterialPSOPrecacheState::Ready);
	Manager.SetPreparationConfigVersion(2);
	EXPECT_FALSE(Old.IsCurrent());
	EXPECT_FALSE(Old.GetProgress().bRequiredReady);
	EXPECT_EQ(Old.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	EXPECT_FALSE(Manager.PrecachePSOs(Params).IsValid());
	Params.PreparationConfig.Version = 2;
	Params.PreparationConfig.Settings.bHybrid = false;
	auto Current = Manager.PrecachePSOs(Params);
	ASSERT_TRUE(Current.IsValid());
	EXPECT_NE(Current.GetValue(), Old.GetValue());
	Manager.InvalidateOutdatedPreparationConfigs();
	EXPECT_TRUE(Current.IsCurrent());
	Manager.Pump([](const auto& Snapshot, auto&, auto&) -> FPSOCollectorResult {
		EXPECT_EQ(Snapshot.PreparationConfig.Version, 2u);
		EXPECT_FALSE(Snapshot.PreparationConfig.Settings.bHybrid);
		return {EPSOCollectorPreparation::Ready};
	});
	EXPECT_TRUE(Current.GetProgress().bRequiredReady);
}

TEST(FPSOPrecacheTests, PreparationConfigSnapshotParticipatesInSharingAndPreservesFailureDiagnostics)
{
	using namespace Durin;
	FMaterialPSORequestManager Manager;
	Manager.SetPreparationConfigVersion(1);
	auto Params = MaterialPSOTestParams();
	Params.PreparationConfig.Version = 1;
	Params.PreparationConfig.FeatureLevel = Params.FeatureLevel;
	auto First = Manager.PrecachePSOs(Params);
	Params.PreparationConfig.bSupportsWireframe = false;
	auto Second = Manager.PrecachePSOs(Params);
	EXPECT_NE(First.GetValue(), Second.GetValue());
	Manager.Pump([](const auto&, auto&, auto&) -> FPSOCollectorResult { return {EPSOCollectorPreparation::Failed, "Fixture collection failure"}; });
	ASSERT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	Manager.SetPreparationConfigVersion(2);
	Manager.InvalidateOutdatedPreparationConfigs();
	EXPECT_FALSE(First.IsCurrent());
	EXPECT_FALSE(First.GetProgress().bRequiredReady);
	EXPECT_EQ(First.GetProgress().State, EMaterialPSOPrecacheState::Failed);
	EXPECT_EQ(First.GetDiagnostic(), "Fixture collection failure");
}

namespace
{
    class FRegistryProbeCollector final : public Durin::IPSOCollector
    {
    public:
        Durin::ERHIFeatureLevel FeatureLevel;
        FRegistryProbeCollector(int32 Index, Durin::ERHIFeatureLevel Level) : IPSOCollector(Index), FeatureLevel(Level) {}
        auto CollectPSOInitializers(const Durin::FSceneRenderPreparationConfig&, const Durin::FMaterial&,
            const Durin::FPSOPrecacheVertexFactoryData&, const Durin::FPSOPrecacheParams&, Durin::FPSOPrecacheDataArray&) -> void override {}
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

TEST(FPSOPrecacheTests, OptionalCompilationDoesNotBlockNewUrgentRequiredCollection)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    auto Optional = Pipelines.Request(true);
    FMaterialPSORequestManager Manager;
    std::vector<FMaterialPSOPrecacheRequestID> Requests;
    for (uint32 Index = 0; Index < 8; ++Index) {
        auto Params = MaterialPSOTestParams(); Params.PreparationConfig.Version = Index;
        Requests.push_back(Manager.PrecachePSOs(Params));
    }
    auto Collect = [&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Pipelines.Describe(Ready), Pipelines.Describe(Optional, false)};
        return {EPSOCollectorPreparation::Ready};
    };
    Manager.Pump(Collect);
    EXPECT_EQ(Optional->GetState(), ERHIPipelineState::Pending);
    for (const auto& Request : Requests) EXPECT_TRUE(Request.GetProgress().bRequiredReady);
    auto Params = MaterialPSOTestParams(); Params.PreparationConfig.Version = 99;
    Params.Priority = EPSOPrecachePriority::Highest;
    auto Urgent = Manager.PrecachePSOs(Params);
    Manager.Pump(Collect);
    EXPECT_TRUE(Urgent.GetProgress().bRequiredReady);
    EXPECT_EQ(Urgent.GetProgress().State, EMaterialPSOPrecacheState::Ready);
}

TEST(FPSOPrecacheTests, LargeOptionalCoverageAndComponentSetsDoNotRejectRequiredWork)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items.push_back(Pipelines.Describe(Ready));
        for (uint32 Index = 0; Index < 128; ++Index) Items.push_back(Pipelines.Describe(Ready, false));
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Ready);
    EXPECT_EQ(Request.GetProgress().Pipelines, 129u);
    FPSOPrecacheComponentData Component;
    Component.SetMaterialPSOPrecacheData(std::vector<FMaterialPSOPrecacheRequestID>(512, Request));
    EXPECT_TRUE(Component.IsReadyForProxyCreation());
}

#if PSO_PRECACHING_VALIDATE
TEST(FPSOPrecacheTests, FullPSOValidationDistinguishesMissLateHitAndFailureWithProvenance)
{
    using namespace Durin;
    using namespace PSOPrecacheValidation;
    struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    auto Data = Pipelines.Describe(Ready);
    Data.PSOCollectorIndex = 3;
    Data.VertexFactoryType = MaterialPSOTestParams().VertexFactoryData.VertexFactoryType;
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Untracked);
    SetEnabled(true);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), -1).Result, EResult::Untracked);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Missed);
    auto Record = Track(Data); ASSERT_TRUE(Record);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::TooLate);
    FMaterialPSOTestPipelines Failing(true);
    auto Failed = Failing.Request(false); ASSERT_EQ(Failed->Wait(), ERHIPipelineState::Failed);
    Observe(Record, Failed->GetStateObservation());
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Failed);
    auto Successful = Track(Data);
    Observe(Successful, Ready->GetStateObservation());
    auto Hit = Check(Data.GetComputeInitializer(), 3);
    EXPECT_EQ(Hit.Result, EResult::Hit);
    EXPECT_EQ(Hit.PSOCollectorIndex, 3);
    EXPECT_EQ(Hit.VertexFactoryType, Data.VertexFactoryType);
    auto Canceled = Track(Data);
    FMaterialPSOTestPipelines Retired;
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
    Observe(Record, Ready->GetStateObservation()); // Retired capture cannot republish into the new index.
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 3).Result, EResult::Missed);
}

TEST(FPSOPrecacheTests, MaterialSubmissionPublishesValidationBeforeReleasingNativeObservations)
{
    using namespace Durin;
    using namespace PSOPrecacheValidation;
    SetEnabled(true);
    struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        auto Data = Pipelines.Describe(Ready); Data.PSOCollectorIndex = 9;
        Items.push_back(Data);
        return {EPSOCollectorPreparation::Ready};
    });
    ASSERT_TRUE(Request.GetProgress().bRequiredReady);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 9).Result, EResult::Hit);
}
#endif

TEST(FPSOPrecacheTests, PendingRequiredCollectionRemainsBoundedAcrossPumps)
{
    using namespace Durin;
    FMaterialPSORequestManager Manager;
    std::vector<FMaterialPSOPrecacheRequestID> Requests;
    for (uint32 Index = 0; Index < 24; ++Index) {
        auto Params = MaterialPSOTestParams(); Params.PreparationConfig.Version = Index;
        Requests.push_back(Manager.PrecachePSOs(Params));
    }
    std::unordered_set<uint64> Collected;
    auto Pending = [&](const auto& Params, auto&, auto& Items) -> FPSOCollectorResult {
        EXPECT_TRUE(Items.empty());
        Items.emplace_back(); // Partial output must never be submitted or kept for the next attempt.
        Collected.insert(Params.PreparationConfig.Version);
        return {EPSOCollectorPreparation::Pending};
    };
    Manager.Pump(Pending); Manager.Pump(Pending);
    EXPECT_EQ(Collected.size(), FMaterialPSORequestManager::MaximumActiveCollections);
    for (const auto& Request : Requests) {
        EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Pending);
        EXPECT_EQ(Request.GetProgress().Pipelines, 0u);
    }
}

TEST(FPSOPrecacheTests, ImmediateCollectionsReturnTheirSlotWithinTheSamePump)
{
    using namespace Durin;
    FMaterialPSORequestManager Manager;
    std::vector<FMaterialPSOPrecacheRequestID> Requests;
    for (uint32 Index = 0; Index < 64; ++Index) {
        auto Params = MaterialPSOTestParams(); Params.PreparationConfig.Version = Index;
        Requests.push_back(Manager.PrecachePSOs(Params));
    }
    uint32 Count = 0;
    Manager.Pump([&](const auto&, auto&, auto&) -> FPSOCollectorResult {
        ++Count; return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Count, Requests.size());
    for (const auto& Request : Requests) EXPECT_TRUE(Request.GetProgress().bRequiredReady);
}

#if PSO_PRECACHING_VALIDATE
TEST(FPSOPrecacheTests, RejectedBatchWithdrawsValidationForRequiredAndOptionalPSOs)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    Pipelines.Close();
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    {
      Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items.push_back(Pipelines.Describe(Ready));
        for (uint32 Index = 0; Index < 8; ++Index) { auto Data = Pipelines.DescribeSlot(Index); Data.bRequired = false; Items.push_back(Data); }
        return {EPSOCollectorPreparation::Ready};
      });
    }
    EXPECT_EQ(Request.GetProgress().Pipelines, 9u);
    EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Failed);
    Request = {};
    Manager.Pump(UnexpectedCollection);
    EXPECT_EQ(Check(Pipelines.DescribeSlot(7).GetComputeInitializer(), 4).Result, EResult::Failed);
}

TEST(FPSOPrecacheTests, NativeCompletionAndCancellationAreVisibleWithoutAnotherMaterialPump)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(true);
    const auto Data = Pipelines.Describe(Native);
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Data};
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Pipelines.Release(); ASSERT_EQ(Native->Wait(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    Request = {}; Native.reset(); Manager.Pump(UnexpectedCollection);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
    // Outcome observation retains readiness independently of the native object.
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    auto A = Track(Pipelines.Describe(Ready)), B = Track(Pipelines.Describe(Ready));
    Withdraw(A);
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::TooLate);
    Observe(B, Ready->GetStateObservation());
    EXPECT_EQ(Check(Pipelines.Describe(Ready).GetComputeInitializer(), 2).Result, EResult::Hit);
}

TEST(FPSOPrecacheTests, AbandonedMaterialRequestStillObservesSharedCompilationOutcome)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(true);
    const auto Data = Pipelines.Describe(Native);
    const auto Outcome = Native->GetStateObservation();
    FMaterialPSORequestManager Manager;
    auto Request = Manager.PrecachePSOs(MaterialPSOTestParams());
    Manager.Pump([&](const auto&, auto&, auto& Items) -> FPSOCollectorResult {
        Items = {Data};
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Request = {}; Native.reset(); Manager.Pump(UnexpectedCollection);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::TooLate);
    Pipelines.Release();
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (Outcome.GetState() == ERHIPipelineState::Pending
        && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
    EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 2).Result, EResult::Hit);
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

TEST(FPSOPrecacheTests, HigherPriorityRequiredSubmissionPrecedesLowerPriorityPreparation)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Ready = Pipelines.Request(false); ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
    bool PreparedLower = false;
    FMaterialPSORequestManager Manager;
    auto Params = MaterialPSOTestParams();
    auto Lower = Manager.PrecachePSOs(Params);
    Params.Priority = EPSOPrecachePriority::Highest;
    Params.PreparationConfig.Version = 2;
    auto Higher = Manager.PrecachePSOs(Params);
    Manager.Pump([&](const auto& P, auto&, auto& Items) -> FPSOCollectorResult {
        if (P.Priority != EPSOPrecachePriority::Highest) {
            EXPECT_TRUE(Higher.GetProgress().bRequiredReady); PreparedLower = true;
        }
        Items.push_back(Pipelines.Describe(Ready));
        return {EPSOCollectorPreparation::Ready};
    });
    EXPECT_TRUE(PreparedLower);
    EXPECT_TRUE(Higher.GetProgress().bRequiredReady);
    EXPECT_TRUE(Lower.GetProgress().bRequiredReady);
}

TEST(FPSOPrecacheTests, ExistingRequiredPriorityIsForwardedBeforePreparationAndOptionalAdmission)
{
    using namespace Durin;
    FMaterialPSOTestPipelines Pipelines;
    auto Required = Pipelines.Request(true);
    bool CheckPromotion = false, Prepared = false;
    FMaterialPSORequestManager Manager;
    auto Params = MaterialPSOTestParams();
    auto Request = Manager.PrecachePSOs(Params);
    auto Collect = [&](const auto& P, auto&, auto& Items) -> FPSOCollectorResult {
        if (CheckPromotion) { EXPECT_EQ(Required->GetPriority(), EPSOPrecachePriority::Highest); Prepared = true; }
        Items.push_back(Pipelines.Describe(Required, P.PreparationConfig.Version < 1));
        return {EPSOCollectorPreparation::Ready};
    };
    Manager.Pump(Collect);
    ASSERT_EQ(Required->GetPriority(), EPSOPrecachePriority::Medium);
    Request.BoostPriority(EPSOPrecachePriority::Highest);
    Params.PreparationConfig.Version = 2;
    auto Other = Manager.PrecachePSOs(Params);
    CheckPromotion = true; Manager.Pump(Collect);
    EXPECT_TRUE(Prepared);
    EXPECT_TRUE(Other.GetProgress().bRequiredReady);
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

TEST(FPSOPrecacheTests, ValidationCompactsRepeatedSuccessfulCanceledAndConcurrentAttempts)
{
    using namespace Durin; using namespace PSOPrecacheValidation;
    SetEnabled(true); struct FCleanup { ~FCleanup() { SetEnabled(false); } } Cleanup;
    FMaterialPSOTestPipelines Pipelines;
    auto Native = Pipelines.Request(false); ASSERT_EQ(Native->Wait(), ERHIPipelineState::Ready);
    const auto Data = Pipelines.Describe(Native);
    FMaterialPSOTestPipelines Retired;
    const auto Canceled = Retired.CancelQueuedRequest();
    for (uint32 Index = 0; Index < 2048; ++Index) {
        auto Attempt = Track(Data); Withdraw(Attempt);
        Attempt = Track(Data); Observe(Attempt, Canceled);
    }
    EXPECT_EQ(GetStatistics().Identities, 1u); EXPECT_EQ(GetStatistics().RetainedAttempts, 0u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::Failed);
    auto A = Track(Data), B = Track(Data);
    auto PendingNative = Pipelines.Request(true);
    const auto Pending = PendingNative->GetStateObservation();
    Observe(A, Pending); Withdraw(B);
    EXPECT_EQ(GetStatistics().RetainedAttempts, 1u);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::TooLate);
    Pipelines.Release(); ASSERT_EQ(PendingNative->Wait(), ERHIPipelineState::Ready);
    EXPECT_EQ(Check(Data.GetComputeInitializer(), 1).Result, EResult::Hit);
    EXPECT_EQ(GetStatistics().RetainedAttempts, 0u);
    for (uint32 Index = 0; Index < 2048; ++Index) {
        Observe(Track(Data), Native->GetStateObservation()); RecordUse(Data.GetComputeInitializer(), 1);
    }
    const auto Stats = GetStatistics();
    EXPECT_EQ(Stats.Identities, 1u); EXPECT_EQ(Stats.RetainedAttempts, 0u); EXPECT_EQ(Stats.Hit, 1u);
    Clear(); EXPECT_EQ(GetStatistics().Identities, 0u);
}
