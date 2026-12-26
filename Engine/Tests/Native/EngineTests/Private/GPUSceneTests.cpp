#include "CachedCommandTestAccess.h"
#include "ComputeShaderUtils.h"
#include "RenderingThreadTest.h"
#if DURIN_WITH_EDITOR
#include "../../MaterialTestCompilation.h"
#endif
#include "MeshDrawCommandTestSupport.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "GPUScene.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/MountPaths.h"
#include "Renderers/MeshRendererShared.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "SceneInfo.h"
#include "SceneTestAccess.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshRenderData.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Backend/RHICompletionBackend.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "RHIContext.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "Renderers/RendererRDGAllocator.h"
#include <gtest/gtest.h>

namespace Durin::RendererPrivate
{
    struct FMeshDrawCommandPassTestAccess
    {
        static_assert(std::is_same_v<decltype(FParallelMeshDrawCommandPass::InstanceCullingContext),
            std::unique_ptr<FInstanceCullingContext>>);
        static auto SetCommands(FParallelMeshDrawCommandPass& Pass, FMeshCommandOneFrameArray Commands) -> void
        {
            Pass.VisibleMeshDrawCommands = std::move(Commands);
            Pass.InstanceCullingContext = std::make_unique<FInstanceCullingContext>(Pass.GetPass());
            Pass.bFinalized = true;
        }

        static void DelaySetup(FParallelMeshDrawCommandPass& Pass, const Tasks::FTaskEvent& Gate)
        {
            Pass.WaitForSetupTask();
            Pass.SetupTask = Tasks::Launch("Test.HoldMeshPassSetup", [Gate] { EXPECT_TRUE(Gate.Wait(5.0)); });
        }

        static void DelayCompaction(FParallelMeshDrawCommandPass& Pass, const Tasks::FTaskEvent& Gate)
        {
            Pass.MaxNumDraws = static_cast<uint32>(Pass.VisibleMeshDrawCommands.size());
            Pass.bFinalized = false;
            Pass.SetupTask = Tasks::Launch("Test.MeshPassSetup", [&Pass] {
                Pass.VisibleMeshDrawCommands.resize(3);
                Pass.bFinalized = true;
            }, Tasks::Prerequisites(Gate));
        }
    };
}

namespace Durin
{
namespace
{
    class FSceneBuffer final : public FRHIBuffer
    {
    public:
        explicit FSceneBuffer(const FRHIBufferCreateDesc& Desc) : FRHIBuffer(Desc), Bytes(Desc.Size) {}
        FByteBuffer Bytes;
    };
		class FGPUSceneRecordingContext : public IRHICommandContext, public IRHICommandSubmission
		{
		public:
            std::shared_ptr<RHIPrivate::FReadbackState> PendingReadback;
            auto RHIEnqueueBufferReadback(FRHIBuffer*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
            {
                ASSERT_FALSE(PendingReadback);
                PendingReadback = std::move(Request);
            }
            std::vector<std::string> RasterOperations;
            uint64 WrittenBytes = 0;
            FRHIGPUQueueTimeline Timeline{FRHIQueueId{}};
            std::vector<FRHIGPUSyncPointRef> Signals;
            bool bCompleteImmediately = true;
            auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) -> void override {}
            auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override
            {
                ASSERT_TRUE(Timeline.RegisterSyncPoint(Signal));
                ASSERT_TRUE(Timeline.AssignTimelineValue(Signal));
                ASSERT_TRUE(Timeline.MarkSubmitted(Signal));
                Signals.push_back(Signal);
                if (bCompleteImmediately) EXPECT_TRUE(Timeline.ObserveCompleted(Signal));
            }
			std::vector<std::string> BarrierOperations;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override
			{ RasterOperations.emplace_back("Begin"); }
			auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
			{ ADD_FAILURE() << "Unexpected vertex buffer binding"; }
			std::vector<std::vector<FRHITransitionInfo>> BufferBatches;
			std::vector<std::vector<FRHITransitionInfo>> TextureBatches;
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginFrame"; }
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
			auto Submit(FBatches) -> void override
			{} // The inline executor flushes the default context at submission boundaries.
			auto RHIEndFrame() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndFrame"; }
			auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDiagnosticRegion"; }
			auto RHIEndDiagnosticRegion() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDiagnosticRegion"; }
			auto RHIEndRenderPass() -> void override
			{ RasterOperations.emplace_back("End"); }
			auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDrawingViewport"; }
			auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDrawingViewport"; }
			auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override
			{ RasterOperations.emplace_back("Viewport"); }
			auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override
			{ RasterOperations.emplace_back("Scissor"); }
			auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetDepthBias"; }
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetGraphicsPipelineState"; }
			auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBindIndexBuffer"; }
			void RHITransition(std::span<const FRHITransitionInfo> Infos) override
			{
				std::vector<FRHITransitionInfo> Buffers, Textures;
				for (const auto& Info : Infos)
				{
					(Info.Buffer ? Buffers : Textures).push_back(Info);
				}
				if (!Buffers.empty())
				{
					BarrierOperations.emplace_back("FullBuffer");
					BufferBatches.emplace_back(std::move(Buffers));
				}
				if (!Textures.empty())
				{
					BarrierOperations.emplace_back("FullTexture");
					TextureBatches.emplace_back(std::move(Textures));
				}
			}
			auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void override
			{ BarrierOperations.emplace_back("BeginSplit"); }
			auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
			{
				BarrierOperations.emplace_back("EndSplit");
				IRHICommandContext::RHIEndTransition(Transition);
			}
			auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination, std::span<const FRHIBufferCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBuffer"; }
			auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBufferToTexture"; }
			auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTextureToBuffer"; }
			auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination, std::span<const FRHITextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTexture"; }
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void override
			{ auto& Bytes = static_cast<FSceneBuffer*>(Buffer)->Bytes; Data.CopyTo(Bytes.data() + Offset); WrittenBytes += Data.GetSize(); }
			auto RHIInitializeTexture(FRHITexture* Texture) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIInitializeTexture"; }
			auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture2D"; }
			auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex, const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView SourceData) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture3D"; }
			auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIReadTexture2D"; return {}; }

			auto RHIBlockUntilGPUIdle() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBlockUntilGPUIdle"; }
			auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIPushConstants"; }
			auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetShaderParameters"; }
			auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIDraw"; }
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIDrawIndexed"; }
		};
    class FDrawOrderContext final : public FGPUSceneRecordingContext
    {
    public:
        std::vector<uint32> FirstVertices;
        uint32 PipelineBinds = 0;
        ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::DontCare;
        auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> void override
        {
            LoadAction = Info.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction;
            FGPUSceneRecordingContext::RHIBeginRenderPass(Info, Name);
        }
        auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override { ++PipelineBinds; }
        auto RHISetDepthBias(float, float, float) -> void override {}
        auto RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>&) -> void override {}
        auto RHIDraw(const FRHIDrawArguments& Args) -> void override { FirstVertices.push_back(Args.FirstVertex); }
    };

		class FGPUSceneTestRHI final : public FDynamicRHI
		{
		public:
			explicit FGPUSceneTestRHI(FGPUSceneRecordingContext& InContext) : Context(InContext)
			{
				Queues.bSplitBarriers = true;
				Queues.Queues.push_back({.Id = {}, .bGraphics = true});
				FRHICapabilities Capabilities;
				Capabilities.SupportedTextureDimensions =
					ERHITextureDimensionFlags::Texture2D
					| ERHITextureDimensionFlags::TextureCube;
				Capabilities.MaxTextureDimension2D = 4096;
				Capabilities.MaxTextureDimensionCube = 4096;
				Capabilities.MaxTextureArrayLayers = 256;
				Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
				Capabilities.MaxStorageBufferRange = 128u << 20;
				Capabilities.bSupportsIndirectDraw = true;
				Capabilities.bSupportsIndirectDispatch = true;
				PublishCapabilities(Capabilities);
			}
            void SetCullingLimits(uint32 Groups, uint32 Bytes, bool bIndirectDraw = true, uint32 Rows = 65535)
            {
                auto Caps = *RHIGetCapabilities();
                Caps.MaxComputeWorkGroupCount = {Groups, Rows, 65535};
                Caps.MaxStorageBufferRange = Bytes;
                Caps.bSupportsIndirectDraw = bIndirectDraw;
                ClearCapabilities();
                PublishCapabilities(Caps);
            }
            auto EnableIndependentComputeForCompilation() -> void
            {
                Queues.bIndependentCompute = true; Queues.Compute = {1};
                Queues.Queues.push_back({.Id = {1}, .OwnershipDomain = 1, .bCompute = true});
            }
			using FDynamicRHI::InitializePipelineStateCache;
			~FGPUSceneTestRHI() override { ClearCapabilities(); }
			auto Init(ERHIInitializationMode) -> void override {}
			auto Shutdown() -> void override {}
			auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override { return Queues; }
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHICreateViewport(const FRHIViewportCreateInfo&) -> TRefCountPtr<FRHIViewport> override { return {}; }
			auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override { return {}; }
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Context; }
			auto RHIGetViewportBackBuffer(FRHIViewport*) -> TRefCountPtr<FRHITexture> override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override { return {}; }
			auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
			{ return {}; }
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> TRefCountPtr<FRHISampler> override { return {}; }
			std::atomic<uint32> FixedStateRequests{};
			auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Value) -> FRasterizerStateRHIRef override
			{
				++FixedStateRequests;
				return FDynamicRHI::RHICreateRasterizerState(Value);
			}
			auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Value) -> FDepthStencilStateRHIRef override
			{
				++FixedStateRequests;
				return FDynamicRHI::RHICreateDepthStencilState(Value);
			}
			auto RHICreateBlendState(const FBlendStateInitializerRHI& Value) -> FBlendStateRHIRef override
			{
				++FixedStateRequests;
				return FDynamicRHI::RHICreateBlendState(Value);
			}
			uint32 ShaderCreationCount = 0;
			auto RHICreateShader(const FRHIShaderCreateDesc& Desc) noexcept -> FShaderRHIRef override
			{
				++ShaderCreationCount;
				return MakeRefCount<FRHIShader>(Desc);
			}
			bool bFailIndirectAllocation = false;
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
			{
				if (bFailIndirectAllocation && EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::DrawIndirect)) return {};
				return MakeRefCount<FSceneBuffer>(Desc);
			}
		private:
			FGPUSceneRecordingContext& Context;
			FRHIQueueCapabilities Queues;
		};


	class FSnapshotProxy final : public FPrimitiveSceneProxy
	{
	public:
		std::optional<FInstanceSceneDataBuffers> Source;
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-1.0), FVector3(1.0)); }
		auto OnTransformChanged() -> void override { if (Source) Source->UpdateTransforms(GetLocalToWorld()); }
		auto GetInstanceSceneDataBuffers() const -> const FInstanceSceneDataBuffers* override { return Source ? &*Source : nullptr; }
	};

	static auto BindBatches(FGPUSceneView& View, FGPUSceneDynamicContext& Submission, uint64 Revision,
		std::span<const FDynamicMeshBatch> Batches) -> bool
	{
		if (!View.Bind(Submission, Revision, Batches.size())) return false;
		for (const auto& Batch : Batches)
			if (!View.WriteDynamicPrimitive(Batch).HasInstanceId()) return false;
		return true;
	}

	class FGPUSceneTests : public Durin::Testing::FRenderingThreadTest
	{
	protected:
		FGPUSceneRecordingContext Backend;
		std::vector<std::string> ExpectedRasterOperations;
		FGPUSceneTestRHI RHI{Backend};
		FDynamicRHI* Previous = GDynamicRHI;
		FRendererRDGAllocator Allocator;
		FRHICommandListExecutor Executor{Backend};
		std::unique_ptr<FSceneTestOwner> Scene;
		auto SetUp() -> void override
		{
			GDynamicRHI = &RHI;
			Scene = std::make_unique<FSceneTestOwner>();
		}
		auto TearDown() -> void override
		{
			Scene.reset();
			EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate& Commands) {
				// The immediate list outlives this case's recording context.
				Commands.SwitchPipeline(ERHIPipeline::None);
				Allocator.Release_RenderThread();
				RHIFlushDeferredResources();
			});
			FlushRenderingCommands();
			EXPECT_EQ(Backend.RasterOperations, ExpectedRasterOperations);
			GDynamicRHI = Previous;
			if (auto* Cache = RHI.RHIGetPipelineStateCache()) Cache->Shutdown();
		}
		auto InitializeDrawCache()
		{
			FRHIPipelineCompileBackend CompileBackend{
			    .FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
			    .FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
			    .CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return MakeRefCount<FRHIGraphicsPipelineState>(); },
			    .CreateCompute = [](const auto&, const auto&) -> FComputePipelineStateRHIRef { return {}; }
			};
			auto Capabilities = *RHI.RHIGetCapabilities();
			Capabilities.MaxColorAttachments = 1;
			RHI.InitializePipelineStateCache(Capabilities, std::move(CompileBackend));
			return Capabilities;
		}
		auto Add(uint64 Id, std::optional<FInstanceSceneDataBuffers> Source = {}) -> FSnapshotProxy*
		{
			auto Proxy = std::make_unique<FSnapshotProxy>();
			Proxy->Source = std::move(Source);
			auto* Raw = Proxy.get();
			FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, FPrimitiveComponentId{Id}, std::move(Proxy), FMatrix(1.0), false);
			Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(**Scene);
			return Raw;
		}
		auto UploadDirectIds(FGPUSceneDynamicContext& Context, std::span<const uint32> Ids) -> FBufferRHIRef
		{
			FRDGBuilder Graph;
			FBufferRHIRef Result;
			if (!Context.Upload(Graph)) return {};
			if (const auto Buffer = Context.UploadInstanceIds(Graph, Ids))
				Graph.QueueBufferExtraction(Buffer, &Result, ERHIAccess::GraphicsShaderRead);
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_TRUE(Context.RegisterGraphUse(Graph));
			return Result;
		}
		auto Info(uint32 Index = 0) -> FPrimitiveSceneInfo& { return *(*Scene)->GetPrimitiveSceneInfos()[Index]; }
		auto Dirty(EGPUSceneDirtyState Value, uint32 Index = 0) -> void
		{
			EnqueueRenderCommand("GPUSceneTest", [&, Value, Index](FRHICommandListImmediate&) { Info(Index).RequestGPUSceneUpdate(Value); });
			FlushRenderingCommands();
		}
		auto Request(FGPUScenePrimitiveHandle Handle, EGPUSceneDirtyState Value) -> bool
		{
			bool Accepted = false;
			EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
				auto& GPU = *(*Scene)->GPUScene;
				Accepted = GPU.ResolvePrimitive(Handle) && GPU.AddPrimitiveToUpdate(Handle.PersistentPrimitiveIndex, Value);
			});
			FlushRenderingCommands(); return Accepted;
		}
		auto Run() -> FGPUSceneUpdateResult
		{
			FGPUSceneUpdateResult Result;
			EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			(*Scene)->UpdateAllPrimitiveSceneInfos();
			FRDGBuilder Graph;
			Graph.Configure({.bEnablePassCulling = true});
			Result = (*Scene)->GPUScene->Update(Graph);
			const auto Written = Backend.WrittenBytes;
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);

			EXPECT_TRUE((*Scene)->GPUScene->CompleteUpdate(Graph, Result));
			EXPECT_EQ(Backend.WrittenBytes - Written, Result.UploadBytes);
			if (Result.UploadBytes) EXPECT_TRUE(Graph.GetGPUCompletion());
			const auto Buffers = (*Scene)->GPUScene->GetResourceBuffers();
			const auto& Params = Result.Parameters;
			ASSERT_TRUE(Params.GPUScenePrimitiveSceneData && Params.GPUSceneInstanceSceneData && Params.GPUSceneInstancePayloadData);
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[0]), Params.GPUScenePrimitiveSceneData->GetBuffer());
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[1]), Params.GPUSceneInstanceSceneData->GetBuffer());
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[2]), Params.GPUSceneInstancePayloadData->GetBuffer());
			});
			FlushRenderingCommands();
			return Result;
		}
		static auto Sources(std::initializer_list<uint32> Ids, FPrimitiveCustomData Last = {}) -> FInstanceSceneDataBuffers
		{
			std::vector<FInstanceSceneData> Source;
			for (const auto Id : Ids) Source.push_back({{Id}, Math::TranslationMatrix(FVector3(Id, 0.0, 0.0)), FBox(FVector3(-1.0), FVector3(1.0)), {}});
			if (!Source.empty()) Source.back().CustomData = Last;
			return FInstanceSceneDataBuffers::TryCreate(Source).value();
		}
	};

	TEST_F(FGPUSceneTests, PersistentIdsSurviveConcurrentGrowthAndRejectRecycledSlots)
	{
		using namespace RendererPrivate;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 1);
		FSceneTestOwner OtherWorld;
		AddStaticCommandTestPrimitives(*OtherWorld, 256);
		EnqueueRenderCommand("ConcurrentPipelineGrowth", [&](FRHICommandListImmediate&) {
			FGraphicsMinimalPipelineStateInitializer Value{{.VertexDeclaration = new FTestMeshDeclaration}};
			const auto Publish = [&](FPrimitiveSceneInfo& Owner, float Width) {
				FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(EMeshPipelinePass::Forward));
				Value.Rasterizer.LineWidth = Width;
				auto Pipeline = AcquirePersistentPipelineState(Value);
				const auto Id = Pipeline.GetId();
				FMeshDrawCommand Draw;
				Draw.bFinalized = Draw.bCached = true;
				Draw.DrawParameters = FRHIDrawArguments{3, 2, 0};
				FCachedCommandTestAccess::Store(Owner, std::move(Pipeline), std::move(Draw));
				return Id;
			};
			const auto Live = Publish(*World.GetPrimitiveSceneInfos().front(), 1.f);
			const auto* Original = Live.Resolve();
			ASSERT_TRUE(Original);
			std::atomic<bool> Ready = false;
			std::jthread Reader([&](std::stop_token Stop) {
				Ready = true;
				do
				{
					const auto* State = Live.Resolve();
					if (State != Original || State->RasterizerState->GetInitializer().LineWidth != 1.f)
					{
						ADD_FAILURE() << "Live pipeline changed during table growth";
						return;
					}
				} while (!Stop.stop_requested());
			});
			while (!Ready.load()) std::this_thread::yield();
			const auto& Owners = OtherWorld->GetPrimitiveSceneInfos();
			FGraphicsMinimalPipelineStateId Stale;
			for (uint32 Index = 0; Index < Owners.size(); ++Index)
				Stale = Publish(*Owners[Index], float(Index + 2));
			const auto Replacement = Publish(*Owners.back(), 259.f);
			EXPECT_EQ(Stale.GetIndex(), Replacement.GetIndex());
			EXPECT_EQ(Stale, Replacement); // Same packed ID, different slot lifetime.
#if DURIN_BUILD_DEBUG
			EXPECT_FALSE(Stale.Resolve());
#endif
			ASSERT_TRUE(Replacement.Resolve());
			EXPECT_EQ(Replacement.Resolve()->RasterizerState->GetInitializer().LineWidth, 259.f);
			OtherWorld->ResetCachedMeshDrawCommands();
			Reader.request_stop();
			Reader.join();
			EXPECT_FALSE(Replacement.Resolve());
			EXPECT_EQ(Live.Resolve(), Original);
			World.ResetCachedMeshDrawCommands();
			EXPECT_FALSE(Live.Resolve());
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, ConcurrentPersistentMissesAcquireOneFixedStateSetPerValue)
	{
		using namespace RendererPrivate;
		std::array<FGraphicsMinimalPipelineStateRef, 16> Results;
		std::array<Tasks::FTask, 16> Requests;
		Tasks::FTaskEvent Gate("MeshPipeline.Start");
		const auto Before = RHI.FixedStateRequests.load();
		for (size_t Index = 0; Index < Results.size(); ++Index)
		{
			Requests[Index] = Tasks::Launch("MeshPipeline.Intern", [&, Index] {
				FGraphicsMinimalPipelineStateInitializer Value;
				Value.Rasterizer.LineWidth = Index % 2 ? 3.f : 4.f;
				Results[Index] = AcquirePersistentPipelineState(Value);
			}, Tasks::Prerequisites(Gate));
		}
		Gate.Trigger();
		ASSERT_TRUE(Tasks::Wait(Requests));
		ASSERT_TRUE(Results[0] && Results[1]);
		EXPECT_NE(Results[0], Results[1]);
		for (size_t Index = 2; Index < Results.size(); ++Index)
			EXPECT_EQ(Results[Index], Results[Index % 2]);
		EXPECT_EQ(RHI.FixedStateRequests.load(), Before + 6);
	}

#if DURIN_WITH_EDITOR
	TEST_F(FGPUSceneTests, MeshPassDefersDeviceShadersUntilPipelineConstruction)
	{
		using namespace RendererPrivate;
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
		MIR::FGraphBuilder Graph(std::span<DMaterialExpression* const>{});
		auto Surface = Graph.FinishSurface({});
		ASSERT_TRUE(Surface);
		MIR::FCompilerInput Input{{.IR = std::move(Surface.IR)}};
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment, VulkanShaderTarget));
		const auto Compiled = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Compiled);
		class FDeclaration final : public FRHIVertexDeclaration
		{
		public:
			FVertexDeclarationElementList Elements{};
			const FVertexDeclarationElementList& GetElements() const override { return Elements; }
		};
		EnqueueRenderCommand("MeshPassLazyDeviceShaders", [&](FRHICommandListImmediate&) {
			const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
			ASSERT_TRUE(Factory);
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward);
			const auto& Material = Compiled->GetCompilationOutput().StaticProperties;
			const FMeshPassProcessorBatch Batch{Material, *Factory, {}, EGeometryTopology::TriangleList, {}};
			FMeshPassShaders Shaders;
			ASSERT_TRUE(Processor.PrepareShaders(Batch.Material, Batch.Factory, Compiled, Shaders));
			EXPECT_EQ(RHI.ShaderCreationCount, 0u);
			const auto Declaration = MakeRefCount<FDeclaration>();
			FMeshPassShaderBindings Pipeline;
			const auto BeforePrepare = RHI.FixedStateRequests.load();
			ASSERT_TRUE(Processor.PreparePipeline(Batch, Shaders, Declaration, Pipeline));
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);
			EXPECT_EQ(RHI.FixedStateRequests.load(), BeforePrepare);
			const auto Layout = Pipeline.GetInitializer().PipelineLayout;
			ASSERT_TRUE(Layout);
			FGraphicsPipelineStateInitializer Initializer;
			ASSERT_TRUE(Processor.BuildPSOInitializer(Batch, Shaders, Declaration, Initializer));
			EXPECT_EQ(Initializer.PipelineLayout, *Layout);
			const auto AfterPrecache = RHI.FixedStateRequests.load();
			ASSERT_TRUE(Processor.PrepareShaders(Batch.Material, Batch.Factory, Compiled, Shaders));
			ASSERT_TRUE(Processor.PreparePipeline(Batch, Shaders, Declaration, Pipeline));
			EXPECT_EQ(Pipeline.GetInitializer().PipelineLayout, Layout);
			EXPECT_EQ(RHI.FixedStateRequests.load(), AfterPrecache);

			// Cache workers hold descriptions until ordered publication, even for a new state.
			FCachedPassMeshDrawListContextDeferred Worker;
			auto Static = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Forward, &Worker);
			auto PrivateBatch = Batch;
			PrivateBatch.PipelineState.Rasterizer.LineWidth = 12.f;
			FMeshPassShaderBindings Pending;
			ASSERT_TRUE(Static->PreparePipeline(PrivateBatch, Shaders, Declaration, Pending));
			EXPECT_EQ(Pending.GetInitializer().Rasterizer.LineWidth, 12.f);
			EXPECT_EQ(RHI.FixedStateRequests.load(), AfterPrecache);
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);

			// Reuse the prepared value across destinations, never a command after its pass dies.
			FParallelMeshDrawCommandPass Other;
			const auto OtherId = Other.GetPipelineStateId(Pipeline.GetInitializer());
			const auto BeforePass = Layout.use_count();
			{
				FParallelMeshDrawCommandPass Pass;
				FGraphicsMinimalPipelineStateId Local;
				FDynamicPassMeshDrawListContext Context(Pass);
				auto Dynamic = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass.GetPass(), &Context);
				ASSERT_TRUE(Dynamic);
				FMeshPassShaderBindings Binding;
				const auto BeforeLocal = RHI.FixedStateRequests.load();
				for (uint32 Index = 0; Index < 8; ++Index)
				{
					ASSERT_TRUE(Dynamic->PreparePipeline(Batch, Shaders, MakeRefCount<FDeclaration>(), Binding));
					EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + (Index ? 3 : 0));
					const auto Id = Pass.GetPipelineStateId(Binding.GetInitializer());
					if (!Index) Local = Id;
					EXPECT_EQ(Local, Id);
					EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + 3);
				}
				auto Variant = Batch;
				for (uint32 Width = 2; Width <= 9; ++Width)
				{
					Variant.PipelineState.Rasterizer.LineWidth = static_cast<float>(Width);
					ASSERT_TRUE(Dynamic->PreparePipeline(Variant, Shaders, Declaration, Binding));
					const auto Id = Pass.GetPipelineStateId(Binding.GetInitializer());
					EXPECT_NE(Local, Id);
					EXPECT_EQ(Id.Resolve(&Pass.GetPipelineStateSet())->RasterizerState->GetInitializer().LineWidth, static_cast<float>(Width));
				}
				EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + 27);
				Variant.PipelineState.Rasterizer.LineWidth = 2.f;
				ASSERT_TRUE(Dynamic->PreparePipeline(Variant, Shaders, Declaration, Binding));
				EXPECT_EQ(Pass.GetPipelineStateId(Binding.GetInitializer()).Resolve(&Pass.GetPipelineStateSet())->RasterizerState->GetInitializer().LineWidth, 2.f);
				EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + 27);
				AddTestMeshDrawCommand(Pass, {}, Pipeline.GetInitializer(), 0);
				const auto& Draw = *Pass.GetMeshDrawCommands().front().Command;
				// Grow the destination after a command has borrowed its first state.
				auto Equivalent = Pipeline.GetInitializer();
				Equivalent.VertexDeclaration = MakeRefCount<FDeclaration>();
				Equivalent.PipelineLayout = std::make_shared<const FPipelineLayoutDesc>(*Equivalent.PipelineLayout);
				auto Growth = Equivalent;
				for (uint32 Width = 10; Width <= 256; ++Width)
				{
					Growth.Rasterizer.LineWidth = static_cast<float>(Width);
					EXPECT_NE(Pass.GetPipelineStateId(Growth), Local);
				}
				EXPECT_EQ(Pass.GetPipelineStateId(Equivalent), Local);
				EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + 256 * 3);
				EXPECT_EQ(Draw.CachedPipelineId, Local);
				EXPECT_EQ(Draw.CachedPipelineId, OtherId);
				EXPECT_NE(Local.Resolve(&Pass.GetPipelineStateSet()), OtherId.Resolve(&Other.GetPipelineStateSet()));
				const auto Owner = AcquirePersistentPipelineState(Pipeline.GetInitializer());
				EXPECT_EQ(AcquirePersistentPipelineState(Equivalent), Owner);
				EXPECT_EQ(RHI.FixedStateRequests.load(), BeforeLocal + 257 * 3);
				auto Persistent = Draw;
				Persistent.CachedPipelineId = Owner.GetId();
				Persistent.bCached = true;
				EXPECT_NE(Draw.CachedPipelineId, Persistent.CachedPipelineId);
				EXPECT_FALSE(Draw.MatchesForDynamicInstancing(Persistent));
#if DURIN_BUILD_DEBUG
				EXPECT_FALSE(Local.Resolve(&Other.GetPipelineStateSet()));
				EXPECT_FALSE(OtherId.Resolve(&Pass.GetPipelineStateSet()));
#endif
				EXPECT_FALSE(Local.Resolve());
				EXPECT_FALSE(FGraphicsMinimalPipelineStateId{}.Resolve());
				FMeshDrawCommandStateCache Recording;
				EXPECT_FALSE(Recording.PipelineId);
				Recording.PipelineId = Persistent.CachedPipelineId;
				EXPECT_EQ(Recording.PipelineId, Owner.GetId());
				EXPECT_EQ(Recording.PipelineId.Resolve(), Owner.GetId().Resolve());
			}
			EXPECT_EQ(Layout.use_count(), BeforePass);
			EXPECT_EQ(Other.GetPipelineStateId(Pipeline.GetInitializer()), OtherId);
			FParallelMeshDrawCommandPass Later;
			AddTestMeshDrawCommand(Later, {}, Pipeline.GetInitializer(), 0);
			EXPECT_EQ(Later.GetMeshDrawCommands().front().Command->CachedPipelineId, OtherId);

			const auto Invalid = Processor.PrepareShaders(Batch.Material, Batch.Factory, nullptr, Shaders);
			ASSERT_FALSE(Invalid);
			EXPECT_FALSE(Shaders.GetMaterialShaders());
			EXPECT_EQ(Invalid.error(), "Mesh pass requires a material shader map.");
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);
		});
		FlushRenderingCommands();
	}
#endif

	TEST(FInstanceCullingTests, WrappedDispatchHonorsAxisAndLinearIndexLimits)
	{
		using namespace FComputeShaderUtils;
		constexpr FGroupCount Limits{65535, 65535, 65535};
		EXPECT_FALSE(GetGroupCountWrapped(0, Limits));
		EXPECT_EQ(GetGroupCountWrapped(65535, Limits), (FGroupCount{65535, 1, 1}));
		EXPECT_EQ(GetGroupCountWrapped(65536, Limits), (FGroupCount{128, 512, 1}));
		EXPECT_EQ(GetGroupCountWrapped(65537, Limits), (FGroupCount{128, 513, 1}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65535, Limits), (FGroupCount{128, 65535, 1}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65535 + 1, Limits), (FGroupCount{128, 128, 512}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65536 + 1, Limits), (FGroupCount{128, 128, 513}));
		EXPECT_EQ(GetMaxGroupCountWrapped({128, 128, 2}), 32768u);
		EXPECT_FALSE(GetGroupCountWrapped(32769, {128, 128, 2}));
		EXPECT_EQ(GetMaxGroupCountWrapped({127, 65535, 65535}), 127u);
		EXPECT_EQ(GetMaxGroupCountWrapped({1026, 8, 65535}), 1026u);
		EXPECT_EQ(GetMaxGroupCountWrapped({128, 0, 1}), 0u);
		constexpr FGroupCount Large{65535, 65535, UINT32_MAX};
		EXPECT_EQ(GetGroupCountWrapped(UINT32_MAX, Large), (FGroupCount{128, 128, 262144}));
		EXPECT_FALSE(GetGroupCountWrapped(UINT32_MAX + 1ull, Large));
	}

	TEST(FPrimitiveUniformParameterTests, PacksSemanticParametersWithSplitOriginAndTypedIds)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		const FVector3 Origin(1e12 + 0.125, -1e12 + 0.25, 1e12 + 0.5);
		const auto Transform = Math::TranslationMatrix(Origin) * Math::ScaleMatrix(FVector3(-2.0, 4.0, 0.5));
		const FBox Bounds(Origin - FVector3(2.0), Origin + FVector3(2.0));
		FPrimitiveCustomData Custom;
		Custom.Values.back() = -3.5f;
		const auto Packed = FPrimitiveUniformShaderParametersBuilder().CustomPrimitiveData(Custom)
			.WorldBounds(Bounds).InstanceSceneData(7, 3).Build(Transform);
		ASSERT_TRUE(Packed);
		const auto& Primitive = *Packed;
		EXPECT_EQ(std::bit_cast<uint32>(Primitive.Data[16].x), 7u);
		EXPECT_EQ(std::bit_cast<uint32>(Primitive.Data[16].y), 3u);
		for (uint32 Axis = 0; Axis < 3; ++Axis)
		{
			EXPECT_DOUBLE_EQ(double(Primitive.Data[12][Axis]) + double(Primitive.Data[13][Axis]), Origin[Axis]);
			EXPECT_FLOAT_EQ(Primitive.Data[14][Axis], -2.f);
			EXPECT_FLOAT_EQ(Primitive.Data[15][Axis], 2.f);
		}
		FInstanceSceneShaderData Instance;
		EXPECT_EQ(Instance.GetActiveDeterminantSign(), 0);
		ASSERT_TRUE(Instance.Build(17, 2, 24, {88}, Transform, Bounds));
		EXPECT_EQ(Instance.GetActiveDeterminantSign(), -1);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[16].x), 17u);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[16].w), 24u);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[17].y), 88u);
		const auto DefaultInstance = FInstanceSceneShaderData::FromPrimitive(Primitive, 17, 24);
		ASSERT_TRUE(Instance.Build(17, 0, 24, {}, Transform, Bounds));
		EXPECT_EQ(DefaultInstance.Data, Instance.Data);
		EXPECT_FLOAT_EQ(Primitive.Data[4].x, -0.5f);
		EXPECT_FLOAT_EQ(Primitive.Data[8].x, -0.5f);
		EXPECT_FLOAT_EQ(Primitive.Data[9].y, 0.25f);
		EXPECT_FLOAT_EQ(Primitive.Data[10].z, 2.f);
		EXPECT_FLOAT_EQ(Primitive.Data[15].w, -1.f);
		EXPECT_FLOAT_EQ(Primitive.Data.back().w, -3.5f);
		EXPECT_EQ(FInstanceSceneShaderData::FromPrimitive({}, 17, 24).Data, FInstanceSceneShaderData{}.Data);
		Custom.Values.back() = std::numeric_limits<float>::quiet_NaN();
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().CustomPrimitiveData(Custom).Build(Transform));
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().Build(FMatrix(0.0)));
		const auto Wide = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().Build(Wide));
	}

	TEST_F(FGPUSceneTests, PublishesHiddenOrdinaryEmptyAndStableInstances)
	{
		Add(1); Add(2, Sources({})); Add(3, Sources({30, 10, 20}));
		const auto Uploaded = Run();
        EXPECT_GT(Uploaded.UploadBytes, 0u);
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            const auto Stats = (*Scene)->GPUScene->GetStatistics();
            EXPECT_EQ(Stats.UploadBytes, Uploaded.UploadBytes);
            EXPECT_EQ(Stats.UploadRanges, Uploaded.UploadRanges);
            EXPECT_EQ(Stats.BufferRebuilds, Uploaded.BufferRebuilds);
            EXPECT_GT(Stats.CapacityBytes, 0u);
        });
        FlushRenderingCommands();
		EXPECT_EQ(Info(0).NumInstanceSceneDataEntries, 1u);
		EXPECT_EQ(Info(1).NumInstanceSceneDataEntries, 0u);
		EXPECT_EQ(Info(2).NumInstanceSceneDataEntries, 3u);
		const auto Data = (*Scene)->GPUScene->GetInstanceSceneData();
		const auto Offset = Info(2).InstanceSceneDataOffset;
		EXPECT_EQ(std::bit_cast<uint32>(Data[Offset].Data[17].y), 10u);
		EXPECT_EQ(std::bit_cast<uint32>(Data[Offset + 2].Data[17].y), 30u);
		EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, SparseUpdateAdmissionDeduplicatesAndDoesNotRescanUnchangedScene)
	{
		auto* Target = Add(1, Sources({10, 20}));
		for (uint64 Index = 2; Index <= 64; ++Index) Add(Index);
		Run();
		FGPUSceneStatistics Before;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { Before = (*Scene)->GPUScene->GetStatistics(); });
		FlushRenderingCommands();
		FPrimitiveCustomData Changed;
		Changed.Values[3] = 42.f;
		Target->Source = Sources({10, 20}, Changed);
		for (uint32 Index = 0; Index < 16; ++Index) Dirty(EGPUSceneDirtyState::InstanceData);
		const auto Patch = Run();
		EXPECT_EQ(Patch.UploadBytes, sizeof(FPrimitiveCustomData));
		EXPECT_EQ(Patch.UploadRanges, 1u);
		EXPECT_FLOAT_EQ((*Scene)->GPUScene->GetInstancePayloadData()[Info().InstanceSceneDataOffset + 1].Values[3], 42.f);
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& GPU = *(*Scene)->GPUScene;
			EXPECT_EQ(GPU.GetStatistics().CPUPrimitiveUpdateVisits, Before.CPUPrimitiveUpdateVisits + 1);
			for (uint32 Index = 0; Index < 16; ++Index) { (*Scene)->UpdateAllPrimitiveSceneInfos(); EXPECT_FALSE(GPU.IsDirty()); }
			EXPECT_EQ(GPU.GetStatistics().CPUPrimitiveUpdateVisits, Before.CPUPrimitiveUpdateVisits + 1);
			// A later scene update in the same frame must still admit work.
			EXPECT_TRUE(GPU.AddPrimitiveToUpdate(Info().GetPersistentIndex()));
			(*Scene)->UpdateAllPrimitiveSceneInfos();
			EXPECT_EQ(GPU.GetStatistics().CPUPrimitiveUpdateVisits, Before.CPUPrimitiveUpdateVisits + 2);
			EXPECT_FALSE(GPU.IsDirty());
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, QueuedRemovalAndReusedSlotDoNotDropTheNewPrimitiveUpdate)
	{
		Add(1); const auto Old = Info().GPUSceneHandle;
		Dirty(EGPUSceneDirtyState::InstanceData);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1});
		FlushRenderingCommands();
		Add(2, Sources({20, 30}));
		EXPECT_EQ(Info().GPUSceneHandle.PersistentPrimitiveIndex, Old.PersistentPrimitiveIndex);
		EXPECT_NE(Info().GPUSceneHandle.Generation, Old.Generation);
		Run();
		EXPECT_EQ(Info().NumInstanceSceneDataEntries, 2u);
		EXPECT_FALSE(Request(Old, EGPUSceneDirtyState::Transform));
		EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, GraphRegistrationUsesCommittedGenerationOutsideUpdateAndAcrossAbandonment)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& GPU = *(*Scene)->GPUScene;
			const auto OldBuffers = GPU.GetResourceBuffers();
			FRDGBuilder FirstGraph, SecondGraph;
			const auto First = GPU.GetShaderParameters(FirstGraph);
			const auto Again = GPU.GetShaderParameters(FirstGraph);
			const auto Second = GPU.GetShaderParameters(SecondGraph);
			ASSERT_TRUE(First.GPUSceneInstanceSceneData); ASSERT_TRUE(Second.GPUSceneInstanceSceneData);
			EXPECT_EQ(First.GPUSceneInstanceSceneData->GetBuffer(), Again.GPUSceneInstanceSceneData->GetBuffer());
			EXPECT_NE(First.GPUSceneInstanceSceneData->GetBuffer(), Second.GPUSceneInstanceSceneData->GetBuffer());
			const auto Allocation = GPU.AllocateDynamicPrimitiveRange(32);
			{
				FRDGBuilder Abandoned;
				const auto Pending = GPU.Update(Abandoned);
				EXPECT_EQ(GPU.GetShaderParameters(Abandoned).GPUSceneResourceGeneration, Pending.Parameters.GPUSceneResourceGeneration);
				FRDGBuilder Reader;
				const auto Committed = GPU.GetShaderParameters(Reader);
				EXPECT_EQ(Committed.GPUSceneNumAllocatedInstances, First.GPUSceneNumAllocatedInstances);
				EXPECT_EQ(Committed.GPUSceneResourceGeneration, First.GPUSceneResourceGeneration);
				EXPECT_LT(Committed.GPUSceneNumAllocatedInstances, Pending.Parameters.GPUSceneNumAllocatedInstances);
			}
			EXPECT_TRUE(GPU.IsDirty());
			FRDGBuilder UpdateGraph;
			const auto Update = GPU.Update(UpdateGraph);
			UpdateGraph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			ASSERT_TRUE(GPU.CompleteUpdate(UpdateGraph, Update));
			FRDGBuilder NewGraph;
			const auto New = GPU.GetShaderParameters(NewGraph);
			EXPECT_GT(New.GPUSceneResourceGeneration, First.GPUSceneResourceGeneration);
			EXPECT_NE(GPU.GetResourceBuffers()[1], OldBuffers[1]);
			EXPECT_EQ(FirstGraph.FindExternalBuffer(OldBuffers[1]), First.GPUSceneInstanceSceneData->GetBuffer());
			GPU.ReleaseDynamicPrimitiveRange(Allocation);
			GPU.ReleaseRHI();
			FRDGBuilder EmptyGraph;
			const auto Empty = GPU.GetShaderParameters(EmptyGraph);
			EXPECT_FALSE(Empty.GPUSceneInstanceSceneData);
			EXPECT_EQ(Empty.GPUSceneNumAllocatedInstances, 0u);
			EXPECT_EQ(FirstGraph.FindExternalBuffer(OldBuffers[1]), First.GPUSceneInstanceSceneData->GetBuffer());
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, ReusedBuilderAddressDoesNotExposeAbandonedUpdateHandles)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& GPU = *(*Scene)->GPUScene;
			const auto Generation = GPU.GetResourceGeneration();
			const auto Allocation = GPU.AllocateDynamicPrimitiveRange(32);
			std::optional<FRDGBuilder> Graph;
			Graph.emplace();
			const auto* Address = &*Graph;
			auto Abandoned = GPU.Update(*Graph);
			Graph.reset();
			Graph.emplace();
			ASSERT_EQ(&*Graph, Address);
			const auto Read = GPU.GetShaderParameters(*Graph);
			ASSERT_TRUE(Read.GPUSceneInstanceSceneData);
			EXPECT_EQ(Read.GPUSceneInstanceSceneData->GetBuffer(), Graph->FindExternalBuffer(GPU.GetResourceBuffers()[1]));
			EXPECT_EQ(Read.GPUSceneResourceGeneration, Generation);
			EXPECT_LT(Read.GPUSceneNumAllocatedInstances, Abandoned.Parameters.GPUSceneNumAllocatedInstances);
			EXPECT_TRUE(GPU.IsDirty());
			const auto Retry = GPU.Update(*Graph);
			Graph->Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_TRUE(GPU.CompleteUpdate(*Graph, Retry));
			GPU.ReleaseDynamicPrimitiveRange(Allocation);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, TypedReadParametersShareSceneAttributesAndValidateExternalContracts)
	{
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto MakeBuffer = [] { return MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("SceneRead", 64, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)); };
			std::array<FBufferRHIRef, 3> Set;
			for (auto& Buffer : Set) Buffer = MakeBuffer();
			const auto Ids = MakeBuffer();
			FRDGBuilder Graph;

			const auto Shared = Graph.CreateUniformBuffer(FGPUSceneResourceParameters::Register(Graph, Set, 0, 0, 0));
			FInstanceCullingDrawParams First{.Scene = Shared};
			First.SetDirectInstanceIds(Graph, Graph.RegisterExternalBuffer(Ids, "Direct", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead));
			ASSERT_TRUE(First.Scene->GPUScenePrimitiveSceneData); ASSERT_TRUE(First.InstanceIds[First.Direct]->GPUSceneInstanceIds->GetBuffer());
			EXPECT_EQ(First.InstanceIds[First.Direct]->GPUSceneInstanceIds->GetBuffer(), Graph.FindExternalBuffer(Ids));
			// Independent pass ID lists do not accumulate into a receiver/cascade-shaped fixed array.
			for (int Index = 0; Index < 64; ++Index)
			{
				const auto Other = MakeBuffer();
				FInstanceCullingDrawParams Parameters{.Scene = Shared};
				Parameters.SetDirectInstanceIds(Graph, Graph.RegisterExternalBuffer(Other, "Other", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead));
				ASSERT_TRUE(Parameters.InstanceIds[Parameters.Direct]->GPUSceneInstanceIds->GetBuffer());
				EXPECT_EQ(Parameters.Scene->GPUSceneInstanceSceneData->GetBuffer(), First.Scene->GPUSceneInstanceSceneData->GetBuffer());
				EXPECT_EQ(Parameters.InstanceIds[Parameters.Direct]->GPUSceneInstanceIds->GetBuffer(), Graph.FindExternalBuffer(Other));
			}
			FRDGBuilder Conflict;
			Conflict.RegisterExternalBuffer(Set[0], "ConflictingRead", ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			EXPECT_DEATH((void)FGPUSceneResourceParameters::Register(Conflict, Set, 0, 0, 0), "external contract conflict");
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, FamilyReservesDisjointDynamicRangesAndPublishesOnceAfterSuccess)
	{
		Add(1, Sources({7, 8}));
		EnqueueRenderCommand("GPUSceneFamilyUpload", [&](FRHICommandListImmediate&) {
			auto GPU = (*Scene)->GPUScene;
			auto& Commands = Executor.GetImmediateCommandList();
			const auto Before = GPU->GetStatistics();
			const auto Previous = GPU->GetResourceBuffers();
			for (const bool bAbandon : {true, false})
			{
				FRDGBuilder Graph;
				if (!bAbandon) Graph.BeginCapture();
				FGPUSceneDynamicContext Family(GPU);

				const std::array<FDynamicMeshBatch, 1> Rows{};
				FMeshDrawCommandPassSet FirstView, SecondView;
				ASSERT_TRUE(BindBatches(FirstView.GPUSceneView, Family, (*Scene)->GPUScene->GetPersistentRevision(), Rows));
				ASSERT_TRUE(BindBatches(SecondView.GPUSceneView, Family, (*Scene)->GPUScene->GetPersistentRevision(), Rows));
				ASSERT_EQ(FirstView.GPUSceneView.NumDynamicInstances, 1u);
				ASSERT_EQ(SecondView.GPUSceneView.NumDynamicInstances, 1u);
				std::vector<uint32> LeftIds, RightIds;
				LeftIds = {FirstView.GPUSceneView.GetPersistentInstance(Info(), {.InstanceSceneDataId = {7}}).value().InstanceId, FirstView.GPUSceneView.FirstDynamicInstance};
				RightIds = {SecondView.GPUSceneView.GetPersistentInstance(Info(), {.InstanceSceneDataId = {8}}).value().InstanceId, SecondView.GPUSceneView.FirstDynamicInstance};
				ASSERT_EQ(FirstView.GPUSceneView.Context, &Family);
				ASSERT_EQ(SecondView.GPUSceneView.Context, &Family);
				ASSERT_EQ(LeftIds.size(), 2u);
				ASSERT_EQ(RightIds.size(), 2u);
				EXPECT_NE(LeftIds[0], RightIds[0]);
				EXPECT_NE(LeftIds[1], RightIds[1]);
				EXPECT_EQ(GPU->GetInstanceSceneData().size(), 4u);
				ASSERT_TRUE(Family.Upload(Graph));
				EXPECT_EQ(Family.GetAttributeUploadRanges(), 3u);
				FSceneUniformBuffer SceneUniforms;
				SceneUniforms.Set(*GPU);
				const auto SceneUniformBuffer = SceneUniforms.GetBuffer(Graph);
				FInstanceCullingDrawParams FirstDraw{.Scene = SceneUniformBuffer}, SecondDraw{.Scene = SceneUniformBuffer};
				FirstDraw.SetDirectInstanceIds(Graph, Family.UploadInstanceIds(Graph, LeftIds));
				SecondDraw.SetDirectInstanceIds(Graph, Family.UploadInstanceIds(Graph, RightIds));
				ASSERT_TRUE(FirstDraw.Scene.operator->());
				EXPECT_TRUE(Graph.ContainsUniformBuffer(FirstDraw.Scene.operator->()));
				EXPECT_EQ(FirstDraw.Scene.operator->(), SecondDraw.Scene.operator->());
				EXPECT_NE(FirstDraw.InstanceIds[FirstDraw.Direct]->GPUSceneInstanceIds->GetBuffer(),
					SecondDraw.InstanceIds[SecondDraw.Direct]->GPUSceneInstanceIds->GetBuffer());
				EXPECT_EQ(GPU->GetResourceBuffers(), Previous);
				EXPECT_EQ(GPU->GetStatistics().InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
				if (!bAbandon)
				{
					const std::array Draws{FirstDraw, SecondDraw};
					std::array<TRefCountPtr<FRHIUniformBuffer>, 2> SceneBindings, InstanceBindings;
					for (size_t Index = 0; Index < Draws.size(); ++Index)
					{
						auto Reads = Graph.AllocParameters<FInstanceCullingDrawParams>();
						Reads.Get() = Draws[Index];
						const auto Pass = Graph.AddPass(Index ? "SecondView" : "FirstView", ERDGPassType::Graphics, Reads,
							[&, Index](FRHICommandListImmediate&, const FInstanceCullingDrawParams& Draw) {
								SceneBindings[Index] = Draw.Scene.GetRHI();
								InstanceBindings[Index] = Draw.InstanceIds[Draw.Direct].GetRHI();
							});
						Graph.MarkPassRoot(Pass, "view reads");
					}
					Graph.Execute(Commands, &Allocator);
					Executor.Submit(ERHISubmitFlags::None);
					EXPECT_TRUE(SceneBindings[0]);
					EXPECT_EQ(SceneBindings[0], SceneBindings[1]);
					EXPECT_TRUE(InstanceBindings[0] && InstanceBindings[1]);
					EXPECT_NE(InstanceBindings[0], InstanceBindings[1]);
					EXPECT_EQ(Graph.Capture().AllocationStatistics.UniformBuffersCreated, 3u);
				}
				EXPECT_EQ(GPU->GetStatistics().UploadBytes, Before.UploadBytes);
				EXPECT_EQ(Family.RegisterGraphUse(Graph), !bAbandon);
				if (bAbandon)
				{
					EXPECT_EQ(GPU->GetResourceBuffers(), Previous);
					EXPECT_TRUE(GPU->IsDirty());
					EXPECT_EQ(GPU->GetStatistics().InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
				}
				else
				{
					EXPECT_EQ(Graph.FindExternalBuffer(GPU->GetResourceBuffers()[1]), SceneUniformBuffer->GPUSceneInstanceSceneData->GetBuffer());
					EXPECT_FALSE(GPU->IsDirty());
					EXPECT_EQ(GPU->GetStatistics().UploadRanges - Before.UploadRanges, 3u);
					EXPECT_EQ(GPU->GetStatistics().InstanceIdUploadBytes - Before.InstanceIdUploadBytes, (LeftIds.size() + RightIds.size()) * sizeof(uint32));
				}
			}
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, NativeIdsUseExtractedStorageAndDynamicFactsOwnTheirStorage)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
			FGPUSceneView Data;
			ASSERT_TRUE(Data.Bind(Context, (*Scene)->GPUScene->GetPersistentRevision()));
			ASSERT_EQ(Data.NumDynamicInstances, 0u);
			const auto ReadData = Data.GetPersistentInstance(Info(), {}).value();
			ASSERT_TRUE(ReadData.HasInstanceId());
			std::vector<uint32> DirectIds(3, ReadData.InstanceId);
			// Compare ownership after both submissions have released transient views.
			auto& Commands = Executor.GetImmediateCommandList();
			FRDGBuilder::WaitForAsyncDeleteTask();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			const auto Buffers = Context.GetGPUScene().GetResourceBuffers();
			const std::array References{Buffers[0]->GetRefCount(), Buffers[1]->GetRefCount(), Buffers[2]->GetRefCount()};
			const auto UploadedIds = UploadDirectIds(Context, DirectIds);
			FRDGBuilder::WaitForAsyncDeleteTask();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			for (size_t Index = 0; Index < Buffers.size(); ++Index)
				EXPECT_EQ(Buffers[Index]->GetRefCount(), References[Index]);
			ASSERT_TRUE(UploadedIds);
			ASSERT_TRUE(Data.Context);
			EXPECT_EQ(&Data.Context->GetGPUScene(), (*Scene)->GPUScene.get());
			EXPECT_EQ(ReadData.InstanceId, Info().InstanceSceneDataOffset);
			FRDGBuilder ParametersGraph;
			FSceneUniformBuffer FirstUniforms;
			FirstUniforms.Set(*(*Scene)->GPUScene);
			const auto FirstBinding = FirstUniforms.GetBuffer(ParametersGraph);
			EXPECT_EQ(FirstBinding->GPUSceneNumAllocatedInstances, (*Scene)->GPUScene->GetInstanceSceneData().size());
			EXPECT_EQ(FirstBinding->GPUSceneResourceGeneration, (*Scene)->GPUScene->GetResourceGeneration());
			FRDGBuilder OtherGraph;
			FSceneUniformBuffer OtherUniforms;
			OtherUniforms.Set(*(*Scene)->GPUScene);
			const auto OtherBinding = OtherUniforms.GetBuffer(OtherGraph);
			EXPECT_TRUE(ParametersGraph.ContainsUniformBuffer(FirstBinding.operator->()));
			EXPECT_FALSE(OtherGraph.ContainsUniformBuffer(FirstBinding.operator->()));
			EXPECT_TRUE(OtherGraph.ContainsUniformBuffer(OtherBinding.operator->()));
			EXPECT_EQ(FirstBinding.operator->(), FirstUniforms.GetBuffer(ParametersGraph).operator->());
			EXPECT_NE(FirstBinding->GPUSceneInstanceSceneData, OtherBinding->GPUSceneInstanceSceneData);
			const auto& Ids = static_cast<FSceneBuffer*>(UploadedIds.GetReference())->Bytes;
			ASSERT_GE(Ids.size(), 3 * sizeof(uint32));
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				uint32 Value; std::memcpy(&Value, Ids.data() + Index * sizeof(uint32), sizeof(uint32));
				EXPECT_EQ(Value, ReadData.InstanceId);
			}
			FGPUSceneDynamicContext Standalone;
			FDynamicMeshBatch Dynamic;
			Dynamic.LocalToWorld = Math::TranslationMatrix(FVector3(13.0, 0.0, 0.0));
			FGPUSceneView Scoped;
			ASSERT_TRUE(BindBatches(Scoped, Standalone, 0, std::span(&Dynamic, 1)));
			ASSERT_TRUE(UploadDirectIds(Standalone, std::span(&Scoped.FirstDynamicInstance, 1)));
			EXPECT_NE(&Scoped.Context->GetGPUScene(), &Data.Context->GetGPUScene());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto& Packed = static_cast<FSceneBuffer*>(Scoped.Context->GetGPUScene().GetResourceBuffers()[1].GetReference())->Bytes;
			FInstanceSceneShaderData Instance; std::memcpy(&Instance, Packed.data(), sizeof(Instance));
			EXPECT_FLOAT_EQ(Instance.Data[12].x, 13.f);
		});
		FlushRenderingCommands();
		EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, StaticViewsReusePublishedRangeWithoutDynamicCollectionOrUpload)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto GPU = (*Scene)->GPUScene;
			FGPUSceneDynamicContext Context{GPU};
			const auto Before = GPU->GetStatistics();
			const auto Size = GPU->GetInstanceSceneData().size();
			for (int Index = 0; Index < 2; ++Index)
			{
				FGPUSceneView View;
				ASSERT_TRUE(View.Bind(Context, (*Scene)->GPUScene->GetPersistentRevision()));
				EXPECT_EQ(View.NumDynamicInstances, 0u);
				EXPECT_EQ(View.GetPersistentInstance(Info(), {}).value().InstanceId, Info().InstanceSceneDataOffset);
			}
			FRDGBuilder Graph;
			ASSERT_TRUE(Context.Upload(Graph));
			EXPECT_EQ(Context.GetAttributeUploadRanges(), 0u);
			EXPECT_EQ(GPU->GetInstanceSceneData().size(), Size);
			EXPECT_EQ(GPU->GetStatistics().UploadBytes, Before.UploadBytes);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, DynamicReservationsUseOrderedBatchesAndGraphScopedBindings)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& Commands = Executor.GetImmediateCommandList();
			auto GPU = (*Scene)->GPUScene;
			FGPUSceneDynamicContext Context{GPU};

			std::array<FDynamicMeshBatch, 2> Rows{};
			std::vector<uint32> DirectIds;
			const auto Bytes = GPU->GetStatistics().UploadBytes;
			FGPUSceneView First;
			ASSERT_TRUE(BindBatches(First, Context, 0, Rows));
			ASSERT_EQ(First.NumDynamicInstances, 2u);
			const auto Old = GPU->GetInstanceSceneData()[First.FirstDynamicInstance];
			Rows[0].CustomInstanceData.Values[0] = 7.f;
			FGPUSceneView Changed;
			ASSERT_TRUE(BindBatches(Changed, Context, 0, Rows));
			ASSERT_EQ(Changed.NumDynamicInstances, 2u);
			EXPECT_TRUE(Changed.FirstDynamicInstance >= First.FirstDynamicInstance + First.NumDynamicInstances
				|| First.FirstDynamicInstance >= Changed.FirstDynamicInstance + Changed.NumDynamicInstances);
			EXPECT_FLOAT_EQ(GPU->GetInstancePayloadData()[First.FirstDynamicInstance].Values[0], 0.f);
			EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span(&Old, 1)), std::as_bytes(GPU->GetInstanceSceneData().subspan(First.FirstDynamicInstance, 1))));
			EXPECT_FLOAT_EQ(GPU->GetInstancePayloadData()[Changed.FirstDynamicInstance].Values[0], 7.f);
			EXPECT_EQ(GPU->GetStatistics().UploadBytes, Bytes);
			DirectIds = {First.FirstDynamicInstance, First.FirstDynamicInstance + 1, Changed.FirstDynamicInstance, Changed.FirstDynamicInstance + 1};
			ASSERT_TRUE(UploadDirectIds(Context, DirectIds));
			EXPECT_EQ(First.Context, Changed.Context);

			EXPECT_EQ(GPU->GetStatistics().InstanceIdBufferCreates, 1u);
			const auto Uploaded = GPU->GetStatistics().UploadBytes;
			FRDGBuilder Graph;
			EXPECT_FALSE(Context.Upload(Graph));
			EXPECT_FALSE(FGPUSceneView{}.Bind(Context, 0, Rows.size()));
			EXPECT_EQ(Context.GetAttributeUploadRanges(), 0u);
			FGPUSceneDynamicContext IndependentContext;
			FGPUSceneView Independent;
			ASSERT_TRUE(BindBatches(Independent, IndependentContext, 0, Rows));
			ASSERT_TRUE(IndependentContext.Upload(Graph));
			EXPECT_GT(IndependentContext.GetAttributeUploadRanges(), 0u);
			Graph.Execute(Commands, &Allocator);
			ASSERT_TRUE(IndependentContext.RegisterGraphUse(Graph));
			EXPECT_EQ(GPU->GetStatistics().UploadBytes, Uploaded);
			ASSERT_EQ(Independent.NumDynamicInstances, 2u); EXPECT_NE(Independent.Context, &Context);
			EXPECT_NE(&Independent.Context->GetGPUScene(), GPU.get());
			FBufferRHIRef Extracted;
			FRDGBuilder PreviousGraph;
			const auto Previous = GPU->GetShaderParameters(PreviousGraph);
			ASSERT_TRUE(Previous.GPUSceneInstanceSceneData);
			PreviousGraph.QueueBufferExtraction(Previous.GPUSceneInstanceSceneData->GetBuffer(), &Extracted, ERHIAccess::GraphicsShaderRead);
			auto* OldBuffer = GPU->GetResourceBuffers()[1].GetReference();
			EXPECT_EQ(PreviousGraph.FindExternalBuffer(OldBuffer), Previous.GPUSceneInstanceSceneData->GetBuffer());
			FGPUSceneDynamicContext Next{GPU};
			std::vector<FDynamicMeshBatch> Larger(128);
			FGPUSceneView LargeView;
			ASSERT_TRUE(BindBatches(LargeView, Next, 0, Larger));
			FRDGBuilder Growth;
			ASSERT_TRUE(Next.Upload(Growth));
			const auto Updated = GPU->GetShaderParameters(Growth);
			ASSERT_TRUE(Updated.GPUSceneInstanceSceneData);
			EXPECT_GT(Updated.GPUSceneInstanceSceneData->GetRange().Size, Previous.GPUSceneInstanceSceneData->GetRange().Size);
			EXPECT_EQ(GPU->GetResourceBuffers()[1].GetReference(), OldBuffer);
			Growth.Execute(Commands, &Allocator);
			ASSERT_TRUE(Next.RegisterGraphUse(Growth));
			EXPECT_NE(GPU->GetResourceBuffers()[1].GetReference(), OldBuffer);
			EXPECT_EQ(Growth.FindExternalBuffer(GPU->GetResourceBuffers()[1]), Updated.GPUSceneInstanceSceneData->GetBuffer());
			PreviousGraph.Execute(Commands, &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Extracted.GetReference(), OldBuffer);

			auto OtherGPU = CreateRenderResource<FGPUScene>();
			FGPUSceneDynamicContext OtherContext{OtherGPU};
			FGPUSceneView Other;
			ASSERT_TRUE(BindBatches(Other, OtherContext, 0, Rows));
			ASSERT_EQ(Other.NumDynamicInstances, 2u); EXPECT_EQ(&Other.Context->GetGPUScene(), OtherGPU.get());
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, MixedDrawsPreserveInstanceOrderWithinSubmission)
    {
        Add(1); Run();
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
            std::array<FDynamicMeshBatch, 2> Rows{};
            FGPUSceneView Data;
            ASSERT_TRUE(BindBatches(Data, Context, (*Scene)->GPUScene->GetPersistentRevision(), Rows));
            ASSERT_EQ(Data.NumDynamicInstances, 2u);
            const FGPUScenePrimitiveData First{Data.FirstDynamicInstance}, Last{Data.FirstDynamicInstance + 1};
            const auto Persistent = Data.GetPersistentInstance(Info(), {}).value();
            EXPECT_EQ(First.InstanceId + 1, Last.InstanceId);
            EXPECT_EQ(Persistent.InstanceId, Info().InstanceSceneDataOffset);
            EXPECT_NE(First.InstanceId, Persistent.InstanceId);
            const std::vector<uint32> DirectIds{First.InstanceId, First.InstanceId, Persistent.InstanceId, Last.InstanceId};
            EXPECT_EQ(Data.Context, &Context);
            const auto UploadedIds = UploadDirectIds(Context, DirectIds);
            ASSERT_TRUE(UploadedIds);
            Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
            ASSERT_TRUE(Data.Context->GetGPUScene().GetResourceBuffers()[1]);
            const auto& Bytes = static_cast<FSceneBuffer*>(UploadedIds.GetReference())->Bytes;
            const std::array Expected{First.InstanceId, First.InstanceId, Persistent.InstanceId, Last.InstanceId};
            ASSERT_GE(Bytes.size(), sizeof(Expected));
            EXPECT_TRUE(std::ranges::equal(std::span(Bytes).first(sizeof(Expected)), std::as_bytes(std::span(Expected))));
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, FailedDynamicWriteReturnsEntireRangeWithoutPublishingIds)
	{
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGPUSceneDynamicContext Context;
			std::array<FDynamicMeshBatch, 2> Rows{};
			Rows[1].CustomInstanceData.Values[0] = std::numeric_limits<float>::quiet_NaN();
			FGPUSceneView Failed;
			FGPUSceneView Persistent;
			ASSERT_TRUE(Persistent.Bind(Context, 0));
			ASSERT_TRUE(Failed.Bind(Context, 0, Rows.size()));
			EXPECT_FALSE(Persistent.WriteDynamicPrimitive(Rows[0]).HasInstanceId());
			EXPECT_EQ(Failed.WriteDynamicPrimitive(Rows[0]).InstanceId, 0u);
			EXPECT_FALSE(FGPUSceneView{}.Bind(Context, 0));
			FRDGBuilder Partial;
			EXPECT_FALSE(Context.Upload(Partial));
			EXPECT_FALSE(Failed.WriteDynamicPrimitive(Rows[1]).HasInstanceId());
			EXPECT_FALSE(Failed.Context);
			Rows[1].CustomInstanceData = {};
			// A dynamic row cannot stand for an entire persistent primitive.
			ASSERT_TRUE(Failed.Bind(Context, 0, Rows.size()));
			Rows[0].bFetchInstanceCountFromScene = true;
			EXPECT_FALSE(Failed.WriteDynamicPrimitive(Rows[0]).HasInstanceId());
			EXPECT_FALSE(Failed.Context);
			Rows[0].bFetchInstanceCountFromScene = false;
			FGPUSceneView Retry;
			ASSERT_TRUE(BindBatches(Retry, Context, 0, Rows));
			EXPECT_EQ(Retry.NumDynamicInstances, 2u);
			EXPECT_EQ(Retry.FirstDynamicInstance, 0u);
			EXPECT_EQ(Context.GetGPUScene().GetInstanceSceneData().size(), 2u);
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, StaleRevisionRejectsDynamicReservationAndInvalidatesEarlierViews)
    {
        Add(1); Run();
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            auto GPU = (*Scene)->GPUScene;
            FGPUSceneDynamicContext Context{GPU};
            const auto Before = GPU->GetInstanceSceneData().size();
            const auto Revision = GPU->GetPersistentRevision();
            FGPUSceneView Bound;
            ASSERT_TRUE(Bound.Bind(Context, (*Scene)->GPUScene->GetPersistentRevision()));
            EXPECT_EQ(Bound.GetPersistentInstance(Info(), {.InstanceSceneDataId = {999}}), std::unexpected(EInstanceSelectionError::InvalidAddress));
            ASSERT_TRUE(GPU->AddPrimitiveToUpdate(Info().GetPersistentIndex(), EGPUSceneDirtyState::Transform));
            EXPECT_EQ(Bound.GetPersistentInstance(Info(), {}), std::unexpected(EInstanceSelectionError::Stale));
            const std::array<FDynamicMeshBatch, 1> Rows{};
            FGPUSceneDynamicContext Next{GPU};
            EXPECT_FALSE(FGPUSceneView{}.Bind(Next, Revision, Rows.size()));
            EXPECT_EQ(GPU->GetInstanceSceneData().size(), Before);
            FRDGBuilder Graph;
            EXPECT_FALSE(Context.Upload(Graph));
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, PublishedRunsKeepStableOffsetsAcrossInactiveRowsAndReplacements)
	{
		const auto Inactive = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		const auto Reversed = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		const std::array Rows{
			FInstanceSceneData{{60}, Reversed}, FInstanceSceneData{{30}}, FInstanceSceneData{{20}},
			FInstanceSceneData{{40}, Inactive}, FInstanceSceneData{{10}, Inactive}, FInstanceSceneData{{50}}};
		auto* Proxy = Add(1, FInstanceSceneDataBuffers::TryCreate(Rows));
		Run();
		const auto Published = Info().InstanceGroups;
		ASSERT_TRUE(Published);
		const auto& Forward = (*Published)[0];
		ASSERT_EQ(Forward.GetPageRuns(0).size(), 2u);
		EXPECT_EQ(Forward.NumRuns, 2u);
		EXPECT_EQ(Forward.FirstRelativeInstance, 1u);
		EXPECT_EQ(Forward.GetPageRuns(0)[0].LastRelativeInstance, 2u);
		EXPECT_EQ(Forward.NumInstances, 3u);
		EXPECT_EQ(Forward.GetPageRuns(0)[0].FirstRelativeInstance, 1u);
		EXPECT_EQ(Forward.GetPageRuns(0)[0].GetNumInstances(), 2u);
		EXPECT_EQ(Forward.GetPageRuns(0)[1].FirstRelativeInstance, 4u);
		EXPECT_EQ(Forward.GetPageRuns(0)[1].GetNumInstances(), 1u);
		ASSERT_EQ((*Published)[1].GetPageRuns(0).size(), 1u);
		EXPECT_EQ(Forward.GetPageRuns(0).data() + Forward.GetPageRuns(0).size(), (*Published)[1].GetPageRuns(0).data());
		EXPECT_EQ((*Published)[1].GetPageRuns(0).front().FirstRelativeInstance, 5u);

		Proxy->Source = Sources({60, 30, 20, 40, 10, 50});
		Dirty(EGPUSceneDirtyState::InstanceData);
		Run();
		EXPECT_FALSE(Info().InstanceGroups);
		EXPECT_EQ(Info().DenseInstanceWinding, 1);
		EXPECT_EQ(Forward.NumInstances, 3u);
		EXPECT_EQ(Forward.GetPageRuns(0)[1].FirstRelativeInstance, 4u);

		const std::array Empty{FInstanceSceneData{{10}, Inactive}, FInstanceSceneData{{20}, Inactive}};
		Proxy->Source = FInstanceSceneDataBuffers::TryCreate(Empty);
		Dirty(EGPUSceneDirtyState::InstanceData);
		Run();
		ASSERT_TRUE(Info().InstanceGroups);
		for (const auto& Group : *Info().InstanceGroups)
		{
			EXPECT_TRUE(Group.GetPageRuns(0).empty());
			EXPECT_EQ(Group.NumInstances, 0u);
		}
		const auto EmptyGroups = Info().InstanceGroups;
		Dirty(EGPUSceneDirtyState::Transform);
		Run();
		EXPECT_EQ(Info().InstanceGroups, EmptyGroups);
	}

	TEST_F(FGPUSceneTests, SparseLayoutReuseDependsOnEachRelativeRow)
	{
		Add(1); // Nonzero base.
		const auto Inactive = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		std::array Rows{FInstanceSceneData{{10}}, FInstanceSceneData{{20}, Inactive},
			FInstanceSceneData{{30}, Mirror}, FInstanceSceneData{{40}}, FInstanceSceneData{{60}, Inactive}};
		auto* Proxy = Add(2, FInstanceSceneDataBuffers::TryCreate(Rows));
		Run();
		const auto Original = Info(1).InstanceGroups;
		ASSERT_TRUE(Original);
		const auto Replace = [&] {
			Proxy->Source = FInstanceSceneDataBuffers::TryCreate(Rows);
			Dirty(EGPUSceneDirtyState::InstanceData, 1);
			EXPECT_GT(Run().UploadBytes, 0u);
			return Info(1).InstanceGroups;
		};

		// Stable IDs and transforms must still update while the run offsets stay valid.
		Rows[3].Id = {50};
		Rows[3].LocalToPrimitive = Math::TranslationMatrix(FVector3(1.0, 0.0, 0.0));
		EXPECT_EQ(Replace(), Original);
		const auto Index = Info(1).GetPersistentIndex();
		EXPECT_FALSE((*Scene)->GPUScene->FindInstanceId(Index, {40}));
		EXPECT_EQ((*Scene)->GPUScene->FindInstanceId(Index, {50}), Info(1).InstanceSceneDataOffset + 3);

		// Preserve both run and instance counts while moving the hole, then the mirror.
		std::swap(Rows[3].LocalToPrimitive, Rows[4].LocalToPrimitive);
		const auto MovedHole = Replace();
		ASSERT_TRUE(MovedHole);
		EXPECT_NE(MovedHole, Original);
		EXPECT_EQ((*MovedHole)[0].GetPageRuns(0).back().FirstRelativeInstance, 4u);
		std::swap(Rows[4].LocalToPrimitive, Rows[2].LocalToPrimitive);
		const auto MovedMirror = Replace();
		ASSERT_TRUE(MovedMirror);
		EXPECT_NE(MovedMirror, MovedHole);
		EXPECT_EQ((*MovedMirror)[1].GetPageRuns(0).front().FirstRelativeInstance, 4u);
		EXPECT_EQ((*Original)[0].GetPageRuns(0).front().FirstRelativeInstance, 0u);
		EXPECT_EQ((*Original)[1].GetPageRuns(0).front().FirstRelativeInstance, 2u);
	}

	TEST_F(FGPUSceneTests, AlternatingWindingsFillBothSlicesAtTheInstanceLimit)
	{
		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		std::vector<FInstanceSceneData> Rows;
		for (uint32 Id = MaximumStaticMeshRenderInstances; Id > 0; --Id)
			Rows.push_back({{Id}, Id % 2 ? FMatrix(1.0) : Mirror});
		Add(1, FInstanceSceneDataBuffers::TryCreate(Rows));
		Run();
		ASSERT_TRUE(Info().InstanceGroups);
		const auto& Groups = *Info().InstanceGroups;
		for (uint32 Sign = 0; Sign < 2; ++Sign)
		{
			const auto& Group = Groups[Sign];
			uint32 Index = 0;
			Group.ForEachRun([&](const FMeshInstanceRun& Run) {
				EXPECT_EQ(Run.FirstRelativeInstance, Index * 2 + Sign);
				EXPECT_EQ(Run.GetNumInstances(), 1u);
				++Index;
			});
			EXPECT_EQ(Index, MaximumStaticMeshRenderInstances / 2);
			EXPECT_EQ(Group.NumInstances, Index);
		}
	}

	TEST_F(FGPUSceneTests, SceneRangeResolvesBoundWindingAndPinsSparseRuns)
	{
		Add(1); // Exercise a nonzero primitive base.
		auto* Proxy = Add(2, Sources({30, 10, 20}));
		FMeshBatch Mesh{.bFetchInstanceCountFromScene = true};
		auto Resolve = [&] {
			Run();
			FGPUScenePrimitiveData Data;
			EnqueueRenderCommand("ResolveSceneInstanceCount", [&](FRHICommandListImmediate&) {
				FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
				FGPUSceneView View;
				ASSERT_TRUE(View.Bind(Context, (*Scene)->GPUScene->GetPersistentRevision()));
				const auto Result = View.GetPersistentInstance(Info(1), Mesh);
				if (!Result) EXPECT_EQ(Result.error(), EInstanceSelectionError::Empty);
				else Data = *Result;
			});
			FlushRenderingCommands();
			return Data;
		};
		const auto Initial = Resolve();
		ASSERT_FALSE(Info(1).InstanceGroups);
		EXPECT_GT(Initial.InstanceId, 0u);
		EXPECT_EQ(Initial.GetInstanceCountOverride(), 3u);
		EXPECT_FALSE(Initial.Runs);
		EXPECT_FALSE(Initial.FitsInstanceCount(Initial.InstanceId + 2));
		Proxy->Source = Sources({10});
		Dirty(EGPUSceneDirtyState::InstanceData, 1);
		const auto Smaller = Resolve();
		EXPECT_EQ(Smaller.GetInstanceCountOverride(), 1u);
		EXPECT_EQ(Initial.GetInstanceCountOverride(), 3u);
		EXPECT_FALSE(Info(1).InstanceGroups);

		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		const std::array Mixed{FInstanceSceneData{{10}}, FInstanceSceneData{{20}}, FInstanceSceneData{{30}, Mirror}};
		Proxy->Source = FInstanceSceneDataBuffers::TryCreate(Mixed);
		Dirty(EGPUSceneDirtyState::InstanceData, 1);
		const auto Sparse = Resolve();
		ASSERT_TRUE(Sparse.Runs);
		EXPECT_EQ(Sparse.GetInstanceCountOverride(), 2u);
		ASSERT_TRUE(Info(1).InstanceGroups);
		const auto& Groups = *Info(1).InstanceGroups;
		ASSERT_EQ(Groups[0].GetPageRuns(0).size(), 1u);
		EXPECT_EQ(Groups[0].GetPageRuns(0).front().GetNumInstances(), 2u);
		ASSERT_EQ(Groups[1].GetPageRuns(0).size(), 1u);
		EXPECT_EQ(Groups[1].GetPageRuns(0).front().FirstRelativeInstance, 2u);

		const std::array Reversed{FInstanceSceneData{{20}, Mirror}, FInstanceSceneData{{10}, Mirror}};
		Proxy->Source = FInstanceSceneDataBuffers::TryCreate(Reversed);
		Dirty(EGPUSceneDirtyState::InstanceData, 1);
		EXPECT_FALSE(Resolve().HasInstanceId());
		EXPECT_FALSE(Info(1).InstanceGroups);
		Mesh.Winding = -1;
		EXPECT_EQ(Resolve().GetInstanceCountOverride(), 2u);
	}

	TEST_F(FGPUSceneTests, PersistentRunsPreserveDrawOrderWithoutDynamicAllocation)
	{
		Add(1, Sources({10, 20, 30, 40}));
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
			const auto MakeRuns = [](uint32 FirstCount) {
				auto Owner = FMeshInstanceGroups::Create<1>(1u, std::array{FirstCount + 1, 0u}, [&](uint32) {
					return FMeshInstanceRunPage(std::array{2u, 0u}, [&](uint32, auto Slice) {
						Slice[0] = {2, FirstCount + 1};
						Slice[1] = {0, 0};
					});
				});
				return std::shared_ptr<const FMeshInstanceRuns>(Owner, &(*Owner)[0]);
			};
			FMeshDrawCommandPassSet Resolved;
			ASSERT_TRUE(Resolved.GPUSceneView.Bind(Context, (*Scene)->GPUScene->GetPersistentRevision()));
			EXPECT_FALSE(Resolved.GPUSceneView.GetPersistentInstance(Info(), {.InstanceRuns = MakeRuns(3)}));
			EXPECT_FALSE(Resolved.GPUSceneView.GetPersistentInstance(Info(), {.InstanceRuns = MakeRuns(0)}));
			const auto Runs = MakeRuns(2);
			const FMeshBatch Mesh{.InstanceRuns = Runs};
			using namespace RendererPrivate;
			// A direct pass consumes both ranges and individual ISM draws in source order.
			auto& Commands = Executor.GetImmediateCommandList();
			FRDGBuilder SetupGraph;
			ASSERT_TRUE(Context.Upload(SetupGraph));
			const auto Data = Resolved.GPUSceneView.GetPersistentInstance(Info(), Mesh).value();
			EXPECT_EQ(Data.GetInstanceCountOverride(), 3u);
			EXPECT_EQ(Data.Runs, Runs);
			EXPECT_EQ(Data.SceneInstanceCount, 4u);
			EXPECT_TRUE(Data.FitsInstanceCount(4));
			EXPECT_FALSE(Data.FitsInstanceCount(3));
			EXPECT_EQ(Resolved.GPUSceneView.NumDynamicInstances, 0u);
			EXPECT_EQ(Context.GetGPUScene().GetInstanceSceneData().size(), 4u);
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			auto& Pass = Resolved.Get(EMeshPipelinePass::GBuffer);
			Pass.AddCachedMeshDrawCommand(Command, {}, Pass.AddInstance({.SceneData = Data}));
			const auto Dense = Resolved.GPUSceneView.GetPersistentInstance(Info(), {.bFetchInstanceCountFromScene = true}).value();
			ASSERT_EQ(Dense.GetInstanceCountOverride(), 4u);
			EXPECT_FALSE(Dense.Runs);
			EXPECT_TRUE(Dense.FitsInstanceCount(4));
			EXPECT_FALSE(Dense.FitsInstanceCount(3));
			EXPECT_FALSE(Resolved.GPUSceneView.GetPersistentInstance(Info(),
				{.bFetchInstanceCountFromScene = true, .InstanceRuns = Runs}));
			for (uint32 Id : {40u, 20u})
				Pass.AddCachedMeshDrawCommand(Command, {}, Pass.AddInstance({.SceneData =
					Resolved.GPUSceneView.GetPersistentInstance(Info(), {.InstanceSceneDataId = {Id}}).value()}));
			Pass.AddCachedMeshDrawCommand(Command, {}, Pass.AddInstance({.SceneData = Dense}));
			ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Resolved, Context, false, 4));

			// Both unavailable preparation and rejected admission must preserve the sparse shadow IDs.
			FSceneUniformBuffer Uniforms;
			Uniforms.Set(Context.GetGPUScene());
			FInstanceCullingResources Resources;
			RHI.SetCullingLimits(1, sizeof(FRHIDrawIndexedIndirectArguments) - 1);
			FInstanceCullingManager Manager(SetupGraph, Uniforms, Resources);
			RHI.SetCullingLimits(65535, 128u << 20);
			constexpr auto Type = EMeshPipelinePass::ShadowDepth;
			const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			const auto Metadata = FMeshDrawCommandMetadata::Build({.bIndexed = true, .ElementCount = 3},
				Pipeline->VertexDeclaration->GetElements(), EMaterialBlendMode::Opaque, GetMeshInstanceSource(Mesh), false, false);
			EXPECT_EQ(Metadata.Culling, EMeshInstanceCulling::Required);
			EXPECT_FALSE(Metadata.bSupportsDynamicInstancing);
			FMeshDrawCommand ShadowCommand;
			ShadowCommand.bCached = ShadowCommand.bFinalized = true;
			ShadowCommand.CachedPipelineId = Pipeline.GetId();
			ShadowCommand.IndexBuffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("ShadowIndices", 20, 4, EBufferUsageFlags::IndexBuffer));
			const FRHIDrawIndexedArguments Geometry{3, 1, 2, -1, 0};
			ShadowCommand.DrawParameters = Geometry;
			// Decode the admitted indirect candidates and compare with the direct upload below.
			FInstanceCullingManager IndirectManager(SetupGraph, Uniforms, Resources);
			auto Indirect = IndirectManager.CreateContext(IndirectManager.RegisterView(FSceneView{}), Type, false);
			ASSERT_TRUE(Indirect);
			auto& Admitted = *SetupGraph.AllocObject<FMeshDrawCommandPassSet>();
			Admitted.GPUSceneView = Resolved.GPUSceneView;
			auto& IndirectDepth = Admitted.Get(Type);
			IndirectDepth.AddCachedMeshDrawCommand(ShadowCommand, {}, IndirectDepth.AddInstance({
				.SceneData = Data, .Metadata = Metadata}));
			ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Admitted, Context, false, 4, std::move(Indirect)));
			IndirectDepth.WaitForSetupTask();
			ASSERT_EQ(IndirectDepth.GetInstanceCullingContext().GetArguments().size(), 1u);
			const auto& Args = IndirectDepth.GetInstanceCullingContext().GetArguments().front();
			EXPECT_EQ(Args.InstanceCount, 3u);
			EXPECT_EQ(Args.FirstIndex, Geometry.FirstIndex);
			EXPECT_EQ(Args.VertexOffset, Geometry.VertexOffset);
			EXPECT_EQ(Args.IndexCount, Geometry.IndexCount);
			std::vector<uint32> IndirectIds;
			for (const auto& Item : IndirectDepth.GetInstanceCullingContext().GetGenericLoadBalancer().GetItems())
				for (uint32 I = 0; I < Item.GetNumInstances(); ++I)
					IndirectIds.push_back(Item.GetInstanceDataOffset() + I);
			std::array<FBufferRHIRef, 2> ShadowExtracted;
			for (const bool WithGeneratedIds : {false, true})
			{
				auto& Draws = *SetupGraph.AllocObject<FMeshDrawCommandPassSet>();
				Draws.GPUSceneView = Resolved.GPUSceneView;
				auto& Depth = Draws.Get(Type);
				Depth.AddCachedMeshDrawCommand(ShadowCommand, {}, Depth.AddInstance({
					.SceneData = Data, .Metadata = Metadata}));
				auto Plan = WithGeneratedIds ? Manager.CreateContext(Manager.RegisterView(FSceneView{}), Type, false) : nullptr;
				ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Draws, Context, true, 4, std::move(Plan)));
				FInstanceCullingTelemetry Stats;
				FInstanceCullingDrawParams Shadow;
				if (WithGeneratedIds)
				{
					ASSERT_TRUE(Manager.RegisterPass(Depth, Stats, false));
					ASSERT_TRUE(Manager.SealPhase(Type));
				}
				ASSERT_TRUE(Depth.BuildRenderingCommands(SetupGraph, Shadow));
				EXPECT_EQ(Stats.GPUCullingOverflowCandidates, WithGeneratedIds ? 3u : 0u);
				EXPECT_FALSE(Shadow.DrawIndirectArgsBuffer.GetBuffer());
				ASSERT_TRUE(Shadow.InstanceIds[Shadow.Direct].operator->());
				ASSERT_EQ(Depth.GetMeshDrawCommands().size(), 1u);
				EXPECT_EQ(Depth.GetMeshDrawCommands().front().NumInstances, 3u);
				SetupGraph.QueueBufferExtraction(Shadow.InstanceIds[Shadow.Direct]->GPUSceneInstanceIds->GetBuffer(),
					&ShadowExtracted[WithGeneratedIds], ERHIAccess::GraphicsShaderRead);
			}
			FInstanceCullingDrawParams Params;
			ASSERT_TRUE(Pass.BuildRenderingCommands(SetupGraph, Params));
			ASSERT_TRUE(Params.InstanceIds[Params.Direct].operator->());
			EXPECT_TRUE(Pass.GetSetupTask().IsValid());
			EXPECT_TRUE(Pass.GetSetupTask().IsCompleted());
			ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 4u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[1].PrimitiveIdBufferOffset, 3u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[2].PrimitiveIdBufferOffset, 4u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[3].PrimitiveIdBufferOffset, 5u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[3].NumInstances, 4u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[0].InstanceIdStream, FInstanceCullingDrawParams::Direct);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[0].PrimitiveIdBufferOffset, 0u);
			FBufferRHIRef Extracted;
			SetupGraph.QueueBufferExtraction(Params.InstanceIds[Params.Direct]->GPUSceneInstanceIds->GetBuffer(), &Extracted, ERHIAccess::GraphicsShaderRead);
			SetupGraph.Execute(Commands, &Allocator);
			ASSERT_TRUE(Context.RegisterGraphUse(SetupGraph));
			ASSERT_TRUE(Extracted);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Base = Info().InstanceSceneDataOffset;
			const std::array Expected{Base + 2, Base + 3, Base, Base + 3, Base + 1, Base, Base + 1, Base + 2, Base + 3};
			const auto ExpectedShadow = std::as_bytes(std::span(Expected).first(3));
			EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span(IndirectIds)), ExpectedShadow));
			for (const auto& Buffer : ShadowExtracted)
			{
				ASSERT_TRUE(Buffer);
				const auto& ShadowBytes = static_cast<FSceneBuffer*>(Buffer.GetReference())->Bytes;
				ASSERT_GE(ShadowBytes.size(), ExpectedShadow.size());
				EXPECT_TRUE(std::ranges::equal(std::span(ShadowBytes).first(ExpectedShadow.size()), ExpectedShadow));
			}
			const auto& Bytes = static_cast<FSceneBuffer*>(Extracted.GetReference())->Bytes;
			ASSERT_GE(Bytes.size(), sizeof(Expected));
			EXPECT_TRUE(std::ranges::equal(std::span(Bytes).first(sizeof(Expected)), std::as_bytes(std::span(Expected))));
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, PersistentDrawRejectsRemovedAndReusedSceneSlots)
    {
        Add(1); Run();
        uint64 Revision = 0;
        const auto Old = Info().GPUSceneHandle;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { Revision = (*Scene)->GPUScene->GetPersistentRevision(); });
        FlushRenderingCommands();
        FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1});
        FlushRenderingCommands(); Add(2); Run();
        ASSERT_EQ(Info().GetPersistentIndex(), Old.PersistentPrimitiveIndex);
        EXPECT_NE(Info().GPUSceneHandle.Generation, Old.Generation);
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
            FGPUSceneView View;
            EXPECT_FALSE(View.Bind(Context, Revision));
            ASSERT_TRUE(View.Bind(Context, Context.GetGPUScene().GetPersistentRevision()));
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, DirectPassAdmissionDistinguishesPolicyCapabilitiesAndMissingShader)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FInstanceCullingResources Resources;
            FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::GBuffer);
            auto Admit = [&](bool Indirect, bool Supported) {
                RHI.SetCullingLimits(65535, 128u << 20, Supported);
                FSceneUniformBuffer SceneUniforms;
                FRDGBuilder Graph;
                FInstanceCullingManager Manager(Graph, SceneUniforms, Resources);
                FSceneViewRenderOptions Options;
                Options.bEnableIndirectDraws = Indirect;
                Options.bEnableGPUCulling = true;
                FInstanceCullingTelemetry Stats;
                const FInstanceCullingSetup Setup{Manager, Options, true};
                const auto Context = Setup.AdmitPass(Pass, Manager.RegisterView(FSceneView{}), Stats);
                EXPECT_FALSE(Context->UsesGeneratedIds());
                EXPECT_FALSE(Context->IsCullingEnabled());
                EXPECT_FALSE(Context->ObservesVisibility());
                EXPECT_TRUE(Context->GetArguments().empty());
                EXPECT_EQ(Context->GetCullingBufferBytes(), 0u);
                EXPECT_EQ(Stats.GPUCullingRequestedViews, 1u);
                EXPECT_EQ(Stats.GPUCullingUnsupportedViews, Indirect && !Supported ? 1u : 0u);
                EXPECT_EQ(Stats.GPUCullingResourcesUnavailableViews, Indirect && Supported ? 1u : 0u);
                EXPECT_EQ(Stats.GPUCullingDispatchFailureViews, 0u);
            };
            // This contract fixture publishes no global compute shader.
            Admit(false, false);
            Admit(true, false);
            Admit(true, true);
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, ParallelMeshPassDispatchAggregatesSourcesAndValidatesRanges)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FMeshCommandOneFrameArray Commands(2);
            Commands[0].NumSourceDraws = 64; Commands[0].bSpline = false;
            Commands[1].NumSourceDraws = 3; Commands[1].bSpline = true;
            FParallelMeshDrawCommandPass Pass;
            FMeshDrawCommandPassTestAccess::SetCommands(Pass, std::move(Commands));
            FMeshDrawCommandPassStats Statistics;
            const auto Plain = Pass.Draw(Executor.GetImmediateCommandList());
            const auto Result = Pass.Draw(Executor.GetImmediateCommandList(), {}, nullptr, &Statistics);
            EXPECT_FALSE(Result.bComplete); EXPECT_EQ(Result.Attempted, 67u); EXPECT_EQ(Result.Rejected, 67u);
            EXPECT_EQ(Plain.Attempted, Result.Attempted); EXPECT_EQ(Plain.Rejected, Result.Rejected);
            EXPECT_EQ(Result.NativeSubmissions, 0u);
            ASSERT_EQ(Statistics.DrawData.size(), 2u);
            EXPECT_EQ(Statistics.DrawData[0].bSpline, false); EXPECT_EQ(Statistics.DrawData[0].NumSourceDraws, 64u);
            EXPECT_EQ(Statistics.DrawData[1].bSpline, true); EXPECT_FALSE(Statistics.DrawData[1].bSucceeded);
            FMeshDrawCommandPassStats SubsetStats;
            const auto Subset = Pass.Draw(Executor.GetImmediateCommandList(), 1, 1, {}, nullptr, &SubsetStats);
            EXPECT_EQ(Subset.Attempted, 3u); ASSERT_EQ(SubsetStats.DrawData.size(), 1u);
            EXPECT_EQ(SubsetStats.DrawData[0].bSpline, true);
            EXPECT_FALSE(Pass.Draw(Executor.GetImmediateCommandList(), 2, 1, {}, nullptr, &SubsetStats).bComplete);
            EXPECT_TRUE(Pass.Draw(Executor.GetImmediateCommandList(), 2, 0).bComplete);
            EXPECT_EQ(SubsetStats.DrawData.size(), 1u);
            FSceneUniformBuffer SceneUniforms;
            FInstanceCullingResources CullingResources;
            FRDGBuilder CullingGraph;
            FInstanceCullingManager Manager(CullingGraph, SceneUniforms, CullingResources);
            auto Context = Manager.CreateContext(Manager.RegisterView(FSceneView{}), {});
            FMeshDrawCommandPassStats CullingStats;
            auto CullingCommands = FMeshCommandOneFrameArray(Pass.GetMeshDrawCommands().begin(), Pass.GetMeshDrawCommands().end());
            Context->SetupDrawCommands(CullingCommands, {}, nullptr);
            const auto CullingResult = Context->SubmitDrawCommands(Pass.GetMeshDrawCommands(), Pass.GetPipelineStateSet(), {}, 0, 2,
                Executor.GetImmediateCommandList(), nullptr, &CullingStats);
            EXPECT_EQ(CullingResult.Rejected, Plain.Rejected); ASSERT_EQ(CullingStats.DrawData.size(), 2u);
            EXPECT_EQ(CullingStats.DrawData[1].bSpline, true);

        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, ColdParallelDrawRecordingMatchesSerialRangesSourcesAndCounters)
    {
        using namespace RendererPrivate;
        const auto Capabilities = InitializeDrawCache();
        FGraphicsPipelineStateInitializer Description;
        const auto VertexShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
        const auto FragmentShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
        Description.BoundShaders = {VertexShader, FragmentShader};
        class FDeclaration final : public FRHIVertexDeclaration
        {
        public:
            FVertexDeclarationElementList Elements{};
            auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
        };
        const auto Declaration = MakeRefCount<FDeclaration>();
        Description.VertexDeclaration = Declaration;
        Description.RenderTargetLayout.NumColorRenderTargets = 1;
        Description.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
        auto Key = BuildGraphicsPipelineStateKey(Description, &Capabilities);
        ASSERT_TRUE(Key) << ToString(Key.error());
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            constexpr uint32 Count = 513;
            const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
            FMeshPipelineDescription MeshDesc;
            MeshDesc.RenderTargets = Description.RenderTargetLayout;
            FGraphicsMinimalPipelineStateRef Pipeline;
            {
                const auto FirstDeclaration = MakeRefCount<FDeclaration>();
                const auto First = AcquirePersistentPipelineState(
                    MeshDesc.MakeMinimalInitializer(VertexShader, FragmentShader, FirstDeclaration, std::make_shared<const FPipelineLayoutDesc>()));
                MeshDesc.RenderTargets.ColorAttachments[0].RenderTarget.Format = EPixelFormat::BGRA8_UNORM;
                MeshDesc.RenderTargets.ColorAttachments[0].RenderTarget.NumSamples = 4;
                auto Initializer = MeshDesc.MakeMinimalInitializer(VertexShader, FragmentShader, Declaration, std::make_shared<const FPipelineLayoutDesc>());
                Pipeline = AcquirePersistentPipelineState(Initializer);
                EXPECT_EQ(Pipeline, First);
                EXPECT_EQ(Pipeline->AsGraphicsPipelineStateInitializer().VertexDeclaration, FirstDeclaration.GetReference());
                Initializer.bEnableAlphaToCoverage = true;
                EXPECT_NE(Pipeline, AcquirePersistentPipelineState(Initializer));
                Initializer.bEnableAlphaToCoverage = false;
                auto ChangedLayout = std::make_shared<FPipelineLayoutDesc>();
                ChangedLayout->PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
                Initializer.PipelineLayout = ChangedLayout;
                EXPECT_NE(Pipeline, AcquirePersistentPipelineState(Initializer));
            }
            // The shared PSO still owns its original declaration after the first publisher exits.
            ASSERT_TRUE(Pipeline->VertexDeclaration);
            EXPECT_EQ(Pipeline->AsGraphicsPipelineStateInitializer().VertexDeclaration, Pipeline->VertexDeclaration.GetReference());
            std::vector<FMeshDrawCommand> Draws(Count);
            FMeshCommandOneFrameArray Visible;
            for (uint32 Index = 0; Index < Count; ++Index) {
                auto& Draw = Draws[Index]; Draw.bFinalized = true; Draw.CachedPipelineId = Pipeline.GetId();
                Draw.VertexBindings.Shader = Shader;
                Draw.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .FirstVertex = Index * 3};
                FVisibleMeshDrawCommand Item;
                // Inject a missing command to exercise partial recording and rejection counts.
                Item.Command = Index % 17 ? &Draw : nullptr;
                Item.bSpline = Index % 2 != 0;
                Item.NumSourceDraws = Index % 5 + 1;
                Visible.push_back(Item);
            }
            FParallelMeshDrawCommandPass Pass;
            FMeshDrawCommandPassTestAccess::SetCommands(Pass, std::move(Visible));
            FSceneView View; View.ViewRect.X = 7; View.ViewRect.Y = 9; View.ViewRect.Width = 64; View.ViewRect.Height = 32;
            FDrawOrderContext Replay;
            FRHICommandListExecutor DrawExecutor(Replay);
            auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Delayed", 64, 32,
                EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
            enum class ERecording { CompletePass, OpenPass, Serial };
            for (const auto Mode : {ERecording::CompletePass, ERecording::OpenPass, ERecording::Serial}) {
                FRHIRenderPassInfo PassInfo;
                PassInfo.RenderTargetLayout = Description.RenderTargetLayout;
                PassInfo.ColorRenderTargets[0] = Color;
                FRHICommandList Parent; Parent.SwitchPipeline(ERHIPipeline::Graphics);
                Parent.Transition({Color, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
                const auto CompletePass = Mode == ERecording::CompletePass
                    ? std::make_shared<FRHIParallelRenderPassInfo>(PassInfo, FName("DrawTest")) : nullptr;
                if (!CompletePass) Parent.BeginRenderPass(PassInfo, "DrawTest");
                FParallelCommandListSet Set(View, Parent, CompletePass); Set.Width = 4; Set.MinDrawsPerCommandList = 64;
                FMeshDrawCommandPassStats Statistics;
                const auto Result = Pass.DispatchDraw(Mode == ERecording::Serial ? nullptr : &Set, Parent, 3, Count - 7, {}, &Statistics);
                std::vector<uint32> ExpectedFirstVertices;
                size_t Attempted = 0, Successful = 0, Native = 0;
                ASSERT_EQ(Statistics.DrawData.size(), Count - 7);
                for (uint32 Offset = 0; Offset < Statistics.DrawData.size(); ++Offset) {
                    const uint32 Source = Offset + 3;
                    const auto& Data = Statistics.DrawData[Offset];
                    EXPECT_EQ(Data.bSpline, Source % 2 != 0); EXPECT_EQ(Data.NumSourceDraws, Source % 5 + 1);
                    EXPECT_EQ(Data.bSucceeded, Source % 17 != 0);
                    Attempted += Source % 5 + 1;
                    if (Data.bSucceeded) { Successful += Source % 5 + 1; ++Native; ExpectedFirstVertices.push_back(Source * 3); }
                }
                EXPECT_EQ(Result.Attempted, Attempted); EXPECT_EQ(Result.Successful, Successful);
                EXPECT_EQ(Result.Rejected, Attempted - Successful); EXPECT_EQ(Result.NativeSubmissions, Native);
                EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), Native);
                EXPECT_EQ(Parent.IsInsideRenderPass(), !CompletePass);
                if (!CompletePass) Parent.EndRenderPass();
                Parent.FinishRecording();
                Replay.FirstVertices.clear();
                DrawExecutor.GetImmediateCommandList().QueueCommandList(std::move(Parent));
                DrawExecutor.Submit(ERHISubmitFlags::None);
                EXPECT_EQ(Replay.FirstVertices, ExpectedFirstVertices);
            }

            // Independent passes all use slot zero. Rebind across sets, even for equal values.
            {
                FParallelMeshDrawCommandPass A, B, C;
                auto State = MeshDesc.MakeMinimalInitializer(VertexShader, FragmentShader, Declaration, std::make_shared<const FPipelineLayoutDesc>());
                const auto LocalA = A.GetPipelineStateId(State);
                const auto LocalB = B.GetPipelineStateId(State);
                State.Rasterizer.FrontFace = State.Rasterizer.FrontFace == ERHIFrontFace::Clockwise
                    ? ERHIFrontFace::CounterClockwise : ERHIFrontFace::Clockwise;
                const auto LocalC = C.GetPipelineStateId(State);
                ASSERT_EQ(LocalA, LocalB);
                ASSERT_EQ(LocalA, LocalC);
                FRHICommandList Parent;
                Parent.SwitchPipeline(ERHIPipeline::Graphics);
                Parent.Transition({Color, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
                FRHIRenderPassInfo Info;
                Info.RenderTargetLayout = Description.RenderTargetLayout;
                Info.ColorRenderTargets[0] = Color;
                Parent.BeginRenderPass(Info, "ScopedIds");
                FMeshDrawCommandStateCache Cache;
                auto Submit = [&](uint32 Index, const FParallelMeshDrawCommandPass& Owner, FGraphicsMinimalPipelineStateId Id) {
                    auto Draw = Draws[Index];
                    Draw.CachedPipelineId = Id;
                    const FVisibleMeshDrawCommand Item{.Command = &Draw};
                    return Item.SubmitDraw(Parent, Owner.GetPipelineStateSet(), &Cache);
                };
                EXPECT_TRUE(Submit(3, A, LocalA));
#if DURIN_BUILD_DEBUG
                EXPECT_FALSE(Submit(4, B, LocalA));
#endif
                EXPECT_TRUE(Submit(4, A, LocalA));
                EXPECT_TRUE(Submit(5, B, LocalB));
                EXPECT_TRUE(Submit(6, B, Pipeline.GetId()));
                EXPECT_TRUE(Submit(7, C, LocalC));
                EXPECT_TRUE(Submit(8, A, LocalA));
                EXPECT_TRUE(Submit(9, A, Pipeline.GetId()));
                Parent.EndRenderPass();
                Parent.FinishRecording();
                Replay.FirstVertices.clear();
                Replay.PipelineBinds = 0;
                DrawExecutor.GetImmediateCommandList().QueueCommandList(std::move(Parent));
                DrawExecutor.Submit(ERHISubmitFlags::None);
                EXPECT_EQ(Replay.PipelineBinds, 6u);
                EXPECT_EQ(Replay.FirstVertices, (std::vector<uint32>{9, 12, 15, 18, 21, 24, 27}));
            }

            // The complete pass must hand off both children before their setup prerequisite fires.
            Tasks::FTaskEvent Gate("Test.DelayMeshSetup");
            FMeshDrawCommandPassTestAccess::DelayCompaction(Pass, Gate);
            FRDGBuilder Graph;
            auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
            Params->Output[0] = {Graph.RegisterExternalTexture(Color, "Delayed", ERHIAccess::Discard,
                ERHIAccess::ColorAttachmentReadWrite), {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
            FMeshDrawCommandPassStats Stats;
            bool bPublished = false;
            Graph.AddRasterPass("DelayedMesh", Params, [&](FRHICommandListImmediate& Commands) {
                auto Info = FRDGBuilder::GetRenderPassInfo(Commands);
                FParallelCommandListSet Set(View, Commands, Info);
                Set.Width = 4; Set.MinDrawsPerCommandList = 1;
                EXPECT_EQ(Pass.GetMaxNumDraws(), Count);
                Pass.Dispatch(Set, Commands, {}, &Stats, [&](FMeshDrawCommandPassResult Result) {
                    EXPECT_TRUE(Pass.GetSetupTask().IsCompleted());
                    EXPECT_EQ(Result.Attempted, 6u);
                    EXPECT_EQ(Result.Successful, 5u);
                    EXPECT_EQ(Result.Rejected, 1u);
                    bPublished = true;
                });
                EXPECT_FALSE(Pass.GetSetupTask().IsCompleted());
                EXPECT_EQ(Set.Prerequisites.size(), 1u);
                EXPECT_FALSE(bPublished);
                Gate.Trigger();
            }, {.bManualRenderPass = true});
            Replay.FirstVertices.clear();
            Graph.Execute(DrawExecutor.GetImmediateCommandList());
            DrawExecutor.Submit(ERHISubmitFlags::None);
            EXPECT_TRUE(bPublished);
            EXPECT_EQ(Stats.DrawData.size(), 3u);
            EXPECT_EQ(Replay.FirstVertices, (std::vector<uint32>{3, 6}));
        });
        FlushRenderingCommands();
    }


    TEST_F(FGPUSceneTests, CompletePassSizesRecordingAtDispatchAfterRejectionAndCompaction)
    {
        using namespace RendererPrivate;
        InitializeDrawCache();
        EnqueueRenderCommand("MeshRecordingWidth", [](FRHICommandListImmediate&) {
            const auto Workers = GetTaskSchedulerWorkerCount();
            ASSERT_GE(Workers, 2u);
            const auto VS = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
            const auto PS = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
            const auto Pipeline = AcquirePersistentPipelineState(FMeshPipelineDescription{}.MakeMinimalInitializer(
                VS, PS, MakeRefCount<FTestMeshDeclaration>(), std::make_shared<const FPipelineLayoutDesc>()));
            FDrawOrderContext Replay;
            FRHICommandListExecutor DrawExecutor(Replay);
            FSceneView View;
            View.ViewRect.Width = View.ViewRect.Height = 16;
            const auto CheckWidth = [&](uint32 Groups, uint32 Width, uint32 MinDraws, uint32 ExpectedLists) {
                SCOPED_TRACE(Groups);
                constexpr uint32 Sources = 1024;
                FGPUSceneDynamicContext Submission;
                std::vector<FMeshDrawCommand> Draws(Groups);
                FMeshDrawCommandPassSet Passes;
                ASSERT_TRUE(Passes.GPUSceneView.Bind(Submission, 0));
                auto& Pass = Passes.Get(EMeshPipelinePass::GBuffer);
                for (uint32 Index = 0; Index < Groups; ++Index)
                {
                    auto& Draw = Draws[Index];
                    Draw.bFinalized = Draw.bCached = true;
                    Draw.CachedPipelineId = Pipeline.GetId();
                    Draw.VertexBindings.Shader = VS;
                    Draw.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .FirstVertex = Index * 3};
                }
                FRDGBuilder Graph;
                if (Groups)
                {
                    for (uint32 Index = 0; Index < Sources; ++Index)
                    {
                        const auto Bucket = Index * Groups / Sources;
                        Pass.AddCachedMeshDrawCommand(Draws[Bucket], {}, Pass.AddInstance({
                            .SceneData = {Index}, .Metadata = {.bSupportsDynamicInstancing = true}}), int32(Bucket));
                    }
                    ASSERT_TRUE(SetupMeshDrawCommands(Graph, Passes, Submission, true, Sources));
                }
                else Pass.DispatchPassSetup(Sources, [] {}); // All candidates rejected.

                // Model a manual pass declared against the original bound. Setup finishes before execution.
                auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Width", 16, 16,
                    EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
                auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
                Params->Output[0] = {Graph.RegisterExternalTexture(Color, "Width", ERHIAccess::Discard,
                    ERHIAccess::ColorAttachmentReadWrite), {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
                bool Published = false;
                FMeshDrawCommandPassStats Stats;
                Graph.AddRasterPass("Width", Params, [&](FRHICommandListImmediate& Commands) {
                    EXPECT_EQ(Pass.GetMaxNumDraws(), Groups);
                    FParallelCommandListSet Set(View, Commands, FRDGBuilder::GetRenderPassInfo(Commands));
                    Set.Width = Width;
                    Set.MinDrawsPerCommandList = MinDraws;
                    Pass.Dispatch(Set, Commands, {}, &Stats, [&](FMeshDrawCommandPassResult Result) {
                        EXPECT_EQ(Result.Attempted, Groups ? Sources : 0u);
                        EXPECT_EQ(Result.Successful, Result.Attempted);
                        EXPECT_EQ(Result.NativeSubmissions, Groups);
                        Published = true;
                    });
                    EXPECT_EQ(Published, ExpectedLists == 1);
                    EXPECT_TRUE(Set.Prerequisites.empty());
                }, {.bManualRenderPass = true});
                Pass.WaitForSetupTask();
                Replay.RasterOperations.clear();
                Replay.FirstVertices.clear();
                Graph.Execute(DrawExecutor.GetImmediateCommandList());
                DrawExecutor.Submit(ERHISubmitFlags::None);
                EXPECT_TRUE(Published);
                EXPECT_EQ(Stats.DrawData.size(), Groups);
                EXPECT_EQ(Replay.LoadAction, ERHIRenderTargetLoadAction::Clear);
                EXPECT_EQ(std::ranges::count(Replay.RasterOperations, "Begin"), 1);
                EXPECT_EQ(std::ranges::count(Replay.RasterOperations, "End"), 1);
                EXPECT_EQ(std::ranges::count(Replay.RasterOperations, "Viewport"), ExpectedLists);
                ASSERT_EQ(Replay.FirstVertices.size(), Groups);
                for (uint32 Index = 0; Index < Groups; ++Index)
                    EXPECT_EQ(Replay.FirstVertices[Index], Index * 3);
            };
            CheckWidth(0, 8, 64, 1);
            CheckWidth(1, 8, 64, 1);
            CheckWidth(64, 8, 64, 1);
            CheckWidth(65, 8, 64, 2);
            CheckWidth(65, 1, 64, 1);
            CheckWidth(64, 3, 1, std::min(Workers, 3u));
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, RecordingAndPublicationRetireMeshOwnersBeforeNativeReplayWithoutStats)
    {
        using namespace RendererPrivate;
        InitializeDrawCache();
        auto& World = **Scene;
        AddStaticCommandTestPrimitives(World, 1);
        EnqueueRenderCommand("MeshRecordingOwners", [&](FRHICommandListImmediate&) {
            ASSERT_GE(GetTaskSchedulerWorkerCount(), 2u);
            FDrawOrderContext Replay;
            FRHICommandListExecutor DrawExecutor(Replay);
            FGraphicsMinimalPipelineStateId Static;
            std::weak_ptr<const FPipelineLayoutDesc> Local;
            {
                auto& Source = *World.GetPrimitiveSceneInfos().front();
                const auto VS = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
                const auto PS = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
                const auto State = FMeshPipelineDescription{}.MakeMinimalInitializer(VS, PS, MakeRefCount<FTestMeshDeclaration>(),
                    std::make_shared<const FPipelineLayoutDesc>());
                FMeshDrawCommand Draw;
                Draw.bFinalized = Draw.bCached = true;
                Draw.VertexBindings.Shader = VS;
                Draw.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .FirstVertex = 3};
                auto Pipeline = AcquirePersistentPipelineState(State);
                Static = Pipeline.GetId();
                FCachedCommandTestAccess::Prepare(Source, MeshPassMask(EMeshPipelinePass::Forward));
                const auto Slot = FCachedCommandTestAccess::Store(Source, std::move(Pipeline), Draw);
                ASSERT_TRUE(Slot);
                const auto Select = [&] {
                    return World.SelectStaticCommand(Source, *Source.GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
                };
                const auto* Cached = Select().Command;
                ASSERT_TRUE(Cached);
                EXPECT_TRUE(Static.Resolve());
                EXPECT_EQ(Cached->CachedPipelineId, Static);
                FGPUSceneDynamicContext Submission;
                FMeshDrawCommandPassSet Owners;
                ASSERT_TRUE(Owners.GPUSceneView.Bind(Submission, 0));
                auto& Pass = Owners.Get(EMeshPipelinePass::Forward);
                Pass.AddCachedMeshDrawCommand(*Cached, {}, Pass.AddInstance({.SceneData = {0}}));
                {
                    FParallelMeshDrawCommandPass OtherView(EMeshPipelinePass::Forward);
                    OtherView.AddCachedMeshDrawCommand(*Cached, {});
                    ASSERT_EQ(OtherView.GetMeshDrawCommands().front().Command, Cached);
                }
                ASSERT_EQ(Pass.GetMeshDrawCommands().front().Command, Cached);
                Draw.bCached = false;
                Draw.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .FirstVertex = 6};
                {
                    // The RHI copies the layout value. Only the pass retains this particular wrapper.
                    auto LocalState = State;
                    LocalState.PipelineLayout = std::make_shared<const FPipelineLayoutDesc>(*State.PipelineLayout);
                    Local = LocalState.PipelineLayout;
                    AddTestMeshDrawCommand(Pass, Draw, LocalState, Pass.AddInstance({.SceneData = {1}}));
                }
                EXPECT_EQ(Local.use_count(), 1);
                EXPECT_NE(Cached->CachedPipelineId, Pass.GetMeshDrawCommands().back().Command->CachedPipelineId);
                Tasks::FTaskEvent Record("Mesh.AllowRecording"), Publishing("Mesh.Publishing"), Release("Mesh.AllowPublication");
                std::atomic<bool> Published = false;
                FRDGBuilder Graph;
                ASSERT_TRUE(SetupMeshDrawCommands(Graph, Owners, Submission, false, 2));
                auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Owners", 16, 16,
                    EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
                auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
                Params->Output[0] = {Graph.RegisterExternalTexture(Color, "Owners", ERHIAccess::Discard,
                    ERHIAccess::ColorAttachmentReadWrite), {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
                const auto Handle = Graph.AddRasterPass("MeshOwners", Params, [&](FRHICommandListImmediate& Commands) {
                    FSceneView View;
                    View.ViewRect.Width = View.ViewRect.Height = 16;
                    FParallelCommandListSet Set(View, Commands, FRDGBuilder::GetRenderPassInfo(Commands));
                    Set.Width = 2;
                    Set.MinDrawsPerCommandList = 1;
                    Set.Prerequisites.push_back(Tasks::Launch("Mesh.RecordGate", [] {}, Tasks::Prerequisites(Record)));
                    Pass.Dispatch(Set, Commands, {}, nullptr, [&](FMeshDrawCommandPassResult Result) {
                        EXPECT_EQ(Result.NativeSubmissions, 2u);
                        Publishing.Trigger();
                        EXPECT_TRUE(Release.Wait(5.0));
                        EXPECT_EQ(Select().Command, Cached);
                        EXPECT_EQ(Local.use_count(), 1);
                        EXPECT_TRUE(Static.Resolve());
                        Published = true;
                    });
                }, {.bManualRenderPass = true, .bAsyncRecording = true});
                Graph.Execute(DrawExecutor.GetImmediateCommandList());
                EXPECT_FALSE(Publishing.IsCompleted());
                Record.Trigger();
                EXPECT_TRUE(Publishing.Wait(5.0));
                EXPECT_FALSE(Published.load());
                EXPECT_TRUE(Static.Resolve());
                EXPECT_FALSE(Local.expired());
                Release.Trigger();
                Graph.WaitForPassRecording(Handle);
                EXPECT_TRUE(Published.load());
                EXPECT_TRUE(Replay.FirstVertices.empty());
            }
            World.ResetCachedMeshDrawCommands();
            EXPECT_FALSE(Static.Resolve());
            EXPECT_TRUE(Local.expired());
            DrawExecutor.Submit(ERHISubmitFlags::None);
            EXPECT_EQ(Replay.FirstVertices, (std::vector<uint32>{3, 6}));
        });
        FlushRenderingCommands();
    }

    using FParallelRecordingTests = Durin::Testing::FRenderingThreadTest;

    static void SubmitRecordedPass(FRHICommandList&& Parent)
    {
        FGPUSceneRecordingContext Context;
        FRHICommandListExecutor Executor(Context);
        Parent.FinishRecording();
        Executor.GetImmediateCommandList().QueueCommandList(std::move(Parent));
        Executor.Submit(ERHISubmitFlags::None);
        ASSERT_FALSE(Context.RasterOperations.empty());
        EXPECT_EQ(Context.RasterOperations.back(), "End");
    }

    TEST_F(FParallelRecordingTests, ParallelRecordingGroupHonorsPrerequisites)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            ASSERT_EQ(GDynamicRHI, nullptr);
            FRHICommandList Parent; Parent.SwitchPipeline(ERHIPipeline::Graphics); Parent.BeginRenderPass({}, "Prerequisites");
            const auto Before = Parent.WaitAndGetNumRecordedCommands();
            FParallelCommandListSet Set(FSceneView{}, Parent);
            bool bPrerequisiteRan = false, bVisited = false;
            Set.Prerequisites.push_back(Tasks::Launch("Test.DrawPrerequisite", [&] { bPrerequisiteRan = true; }));
            Set.NewParallelCommandList("Test.ParallelDraw", [&](FRHISubCommandList& Child) {
                EXPECT_TRUE(bPrerequisiteRan); bVisited = true; Child.FinishRecording();
            });
            EXPECT_TRUE(Set.Dispatch()); EXPECT_TRUE(bVisited);
            EXPECT_GT(Parent.WaitAndGetNumRecordedCommands(), Before);
            Parent.EndRenderPass(); SubmitRecordedPass(std::move(Parent));
        });
        FlushRenderingCommands();
    }

    TEST_F(FParallelRecordingTests, ParallelRecordingFailureDoesNotInsertSuccessfulSiblings)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            ASSERT_EQ(GDynamicRHI, nullptr);
            FRHICommandList Parent; Parent.SwitchPipeline(ERHIPipeline::Graphics); Parent.BeginRenderPass({}, "FailedGroup");
            const auto Before = Parent.WaitAndGetNumRecordedCommands();
            FParallelCommandListSet Set(FSceneView{}, Parent);
            Set.NewParallelCommandList("Test.IncompleteRecording", [](FRHISubCommandList&) {});
            auto Sibling = Set.NewParallelCommandList("Test.DrawSuccess", [](FRHISubCommandList& Child) { Child.FinishRecording(); });
            EXPECT_FALSE(Set.Dispatch());
            EXPECT_TRUE(Sibling.IsCompleted());
            EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), Before);
            Parent.EndRenderPass(); SubmitRecordedPass(std::move(Parent));
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, AbandonedParallelRecordingDrainsPipelineReadersDuringUnwind)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("AbandonedRecordingGroup", [](FRHICommandListImmediate&) {
            FRHICommandList Parent;
            Parent.SwitchPipeline(ERHIPipeline::Graphics);
            Parent.BeginRenderPass({}, "AbandonedGroup");
            const auto Before = Parent.WaitAndGetNumRecordedCommands();
            for (const bool Observe : {false, true})
            {
                Tasks::FTask Recording;
                std::weak_ptr<const FPipelineLayoutDesc> Layout;
                struct FAbort {};
                try
                {
                    FGPUSceneDynamicContext Submission;
                    FSceneUniformBuffer Uniforms;
                    FInstanceCullingResources Resources;
                    FRDGBuilder Graph;
                    FInstanceCullingManager Manager(Graph, Uniforms, Resources);
                    FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::GBuffer);
                    AddTestMeshDrawCommand(Pass, {}, {{.VertexDeclaration = new FTestMeshDeclaration,
                        .PipelineLayout = std::make_shared<const FPipelineLayoutDesc>()}}, Pass.AddInstance({.SceneData = {0}}));
                    Pass.DispatchPassSetup();
                    ASSERT_TRUE(Pass.DispatchInstanceSetup(Graph, Submission, false, 1,
                        Manager.CreateContext(Manager.RegisterView(FSceneView{}), Pass.GetPass(), true, Observe)));
                    const auto* Draw = Pass.GetMeshDrawCommands().front().Command;
                    Layout = Draw->CachedPipelineId.Resolve(&Pass.GetPipelineStateSet())->PipelineLayout;
                    FParallelCommandListSet Set(FSceneView{}, Parent);
                    Tasks::FTaskEvent Gate("Mesh.Unwind");
                    Set.Prerequisites.push_back(Tasks::Launch("Mesh.DelayReader", [] {}, Tasks::Prerequisites(Gate)));
                    Recording = Set.NewParallelCommandList("Test.AbandonedDraw", [Draw, &Layout, &Pass, Observe](FRHISubCommandList& Child) {
                        EXPECT_FALSE(Layout.expired());
                        EXPECT_EQ(Pass.GetInstanceCullingContext().ObservesVisibility(), Observe);
                        EXPECT_EQ(Draw->CachedPipelineId.Resolve(&Pass.GetPipelineStateSet())->PipelineLayout, Layout.lock());
                        Child.FinishRecording();
                    });
                    EXPECT_FALSE(Recording.IsCompleted());
                    Gate.Trigger();
                    throw FAbort{};
                }
                catch (const FAbort&) {}
                EXPECT_TRUE(Recording.IsCompleted());
                EXPECT_TRUE(Layout.expired());
                EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), Before);
            }
            Parent.EndRenderPass();
            SubmitRecordedPass(std::move(Parent));
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, GraphUniformBuffersAreSharedOnlyByDeclaringPasses)
    {
        ExpectedRasterOperations = {"Begin", "Viewport", "Scissor", "Viewport", "Scissor", "End"};
        EnqueueRenderCommand("SharedGraphUniformBuffers", [&](FRHICommandListImmediate& Commands) {
            FRDGBuilder Graph;
            Graph.BeginCapture();
            Graph.Configure({.bEnablePassCulling = true});
            auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("InstanceData", 128, 4, EBufferUsageFlags::StructuredBuffer));
            Commands.SwitchPipeline(ERHIPipeline::Graphics);
            Commands.Transition({Buffer.GetReference(), ERHIAccess::None, ERHIAccess::GraphicsShaderRead});
            const auto Resource = Graph.RegisterExternalBuffer(Buffer, "InstanceData", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
            const auto View = Graph.CreateSRV({Resource, 16, 64});
            const auto SceneUB = Graph.CreateUniformBuffer(FGPUSceneResourceParameters{View, View, View});
            const auto Ids = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{View});
            const auto PrivateIds = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{View});

            constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
            ASSERT_TRUE(Commands.SetStaticUniformBufferNativeView(Slot, MakeRefCount<FRHIShaderResourceView>(Buffer,
                FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(32).SetNumElements(4))));
            auto Dead = Graph.AllocParameters<FInstanceCullingDrawParams>();
            Dead->Scene = Graph.CreateUniformBuffer(*SceneUB.operator->());
            Graph.AddPass("Culled", ERDGPassType::Graphics, Dead,
                [](FRHICommandListImmediate&, const FInstanceCullingDrawParams&) { ADD_FAILURE(); });

            TRefCountPtr<FRHIUniformBuffer> FirstScene, FirstIds;
            auto First = Graph.AllocParameters<FInstanceCullingDrawParams>();
            First->Scene = SceneUB;
            First->InstanceIds[First->Direct] = Ids;
            First->InstanceIds[First->Visible] = PrivateIds;
            Graph.MarkPassRoot(Graph.AddPass("FirstUse", ERDGPassType::Graphics, First,
                [&](FRHICommandListImmediate& List, const FInstanceCullingDrawParams& Data) {
                    EXPECT_FALSE(List.GetStaticUniformBuffer(Slot).Uniform);
                    EXPECT_FALSE(List.GetStaticUniformBuffer(Slot).NativeView);
                    FirstScene = Data.Scene.GetRHI();
                    FirstIds = Data.InstanceIds[Data.Direct].GetRHI();
                    ASSERT_TRUE(FirstScene && FirstIds);
                    EXPECT_NE(PrivateIds.GetRHI(), nullptr);
                }), "first use");

            std::array<uint64, 2> RecordedOffsets{UINT64_MAX, UINT64_MAX};
            for (uint32 Index = 0; Index < RecordedOffsets.size(); ++Index)
            {
                auto Reader = Graph.AllocParameters<FInstanceCullingDrawParams>();
                Reader->Scene = SceneUB;
                Reader->InstanceIds[Reader->Direct] = Ids;
                Reader->InstanceIds[Reader->Visible] = Ids; // Two declarations, one distinct candidate.
                Graph.MarkPassRoot(Graph.AddPass(Index ? "ReaderB" : "ReaderA", ERDGPassType::Graphics, Reader,
                    [&, Index](FRHICommandList& List, const FInstanceCullingDrawParams& Data) {
                        EXPECT_EQ(Data.Scene.GetRHI(), FirstScene.GetReference());
                        auto* SharedIds = Data.InstanceIds[Data.Direct].GetRHI();
                        ASSERT_EQ(SharedIds, FirstIds.GetReference());
                        ASSERT_NE(SharedIds, nullptr);
                        EXPECT_EQ(PrivateIds.GetRHI(), nullptr);
                        ASSERT_EQ(List.GetStaticUniformBuffer(Slot).Uniform.GetReference(), SharedIds);
                        EXPECT_EQ(List.GetStaticUniformBuffer(Slot).ByteOffset, 0u);
                        List.SetUniformBufferDynamicOffset(Slot, Index * 4);
                        FRHIAlignedBufferRange Range;
                        uint32 Offset = 0;
                        ASSERT_TRUE(List.GetStaticUniformBuffer(Slot).ResolveStorageView(0, sizeof(uint32), Range, Offset));
                        EXPECT_EQ(Range.Buffer, Buffer.GetReference());
                        EXPECT_EQ(Range.Offset + Range.Size, 80u);
                        RecordedOffsets[Index] = Range.Offset + Offset;
                    }), "parallel reader");
            }

            // A mesh sublist starts from the pass default even when its parent already selected an offset.
            auto Mesh = Graph.AllocParameters<FInstanceCullingDrawParams>();
            Mesh->InstanceIds[Mesh->Direct] = Ids;
            Graph.MarkPassRoot(Graph.AddPass("MeshChildren", ERDGPassType::Graphics, Mesh,
                [&](FRHICommandListImmediate& List, const FInstanceCullingDrawParams&) {
                    ASSERT_EQ(List.GetStaticUniformBuffer(Slot).Uniform.GetReference(), FirstIds.GetReference());
                    List.SetUniformBufferDynamicOffset(Slot, 12);
                    List.SwitchPipeline(ERHIPipeline::Graphics);
                    List.BeginRenderPass({}, "MeshChildren");
                    RendererPrivate::FParallelCommandListSet Workers(FSceneView{}, List);
                    for (uint32 I = 0; I < 2; ++I) {
                        Workers.NewParallelCommandList("RecordStaticSlot", [&, I](FRHISubCommandList& Child) {
                            EXPECT_EQ(Ids.GetRHI(), FirstIds.GetReference());
                            EXPECT_EQ(PrivateIds.GetRHI(), nullptr);
                            EXPECT_EQ(SceneUB.GetRHI(), nullptr);
                            EXPECT_EQ(Child.GetStaticUniformBuffer(Slot).Uniform.GetReference(), FirstIds.GetReference());
                            EXPECT_EQ(Child.GetStaticUniformBuffer(Slot).ByteOffset, 0u);
                            Child.SetUniformBufferDynamicOffset(Slot, I * 4);
                            EXPECT_EQ(Child.GetStaticUniformBuffer(Slot).ByteOffset, I * 4);
                            Child.FinishRecording();
                        });
                    }
                    EXPECT_TRUE(Workers.Dispatch());
                    EXPECT_EQ(List.GetStaticUniformBuffer(Slot).ByteOffset, 12u);
                    List.EndRenderPass();
                    FRHICommandList NativeParent;
                    NativeParent.SwitchPipeline(ERHIPipeline::Graphics);
                    NativeParent.BeginRenderPass({}, "NativeChildren");
                    RendererPrivate::FParallelCommandListSet NativeWorkers(FSceneView{}, NativeParent);
                    NativeWorkers.NewParallelCommandList("RecordNativeChild", [&](FRHISubCommandList& Child) {
                        EXPECT_FALSE(Ids.GetRHI());
                        EXPECT_FALSE(Child.GetStaticUniformBuffer(Slot).Uniform);
                        Child.FinishRecording();
                    });
                    EXPECT_TRUE(NativeWorkers.Dispatch());
                    EXPECT_EQ(Ids.GetRHI(), FirstIds.GetReference());
                    NativeParent.EndRenderPass();
                    SubmitRecordedPass(std::move(NativeParent));
                }), "mesh children");

            Graph.Execute(Commands, &Allocator);
            EXPECT_EQ(Commands.GetStaticUniformBuffer(Slot).NativeView->GetBuffer(), Buffer.GetReference());
            EXPECT_EQ(Commands.GetStaticUniformBuffer(Slot).NativeView->GetDesc().Buffer.Offset, 32u);
            Commands.SetStaticUniformBuffer(Slot, nullptr);
            EXPECT_EQ(Ids.GetRHI(), nullptr);
            EXPECT_EQ(SceneUB.GetRHI(), nullptr);
            EXPECT_EQ(RecordedOffsets, (std::array<uint64, 2>{16, 20}));
            EXPECT_EQ(Graph.Capture().AllocationStatistics.UniformBuffersCreated, 3u);
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, CullingDrawParametersResolveDeclaredRangesAndOffsetsOnce)
    {
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate& Commands) {
            auto Ids = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Ids", 128, 4, EBufferUsageFlags::StructuredBuffer));
            auto Arguments = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Args", 128, 4, EBufferUsageFlags::DrawIndirect));
            FRDGBuilder Graph;
            auto P = Graph.AllocParameters<FInstanceCullingDrawParams>();
            Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
            Executor.GetImmediateCommandList().Transition(std::array{
                FRHITransitionInfo::Whole(Ids.GetReference(), ERHIAccess::None, ERHIAccess::GraphicsShaderRead),
                FRHITransitionInfo::Whole(Arguments.GetReference(), ERHIAccess::None, ERHIAccess::IndirectArgumentRead)});
            P->InstanceIds[P->Visible] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV({Graph.RegisterExternalBuffer(Ids, "Ids", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead), 16, 64})});
            const auto SceneBuffer = Graph.FindExternalBuffer(Ids);
            P->Scene = Graph.CreateUniformBuffer(FGPUSceneResourceParameters{
                .GPUScenePrimitiveSceneData = Graph.CreateSRV({SceneBuffer, 32, 48}),
                .GPUSceneInstanceSceneData = Graph.CreateSRV({SceneBuffer, 0, 16}),
                .GPUSceneInstancePayloadData = Graph.CreateSRV({SceneBuffer, 64, 32})});
            P->InstanceIds[P->Direct] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{
                Graph.CreateSRV({SceneBuffer, 8, 32})});
            const auto UndeclaredView = Graph.CreateSRV({SceneBuffer, 32, 48});
            const auto UndeclaredScene = Graph.CreateUniformBuffer(*P->Scene.operator->());
            const auto Undeclared = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{P->InstanceIds[P->Direct]->GPUSceneInstanceIds});
            P->DrawIndirectArgsBuffer = FRDGBufferParameter{Graph.RegisterExternalBuffer(Arguments, "Args", ERHIAccess::IndirectArgumentRead, ERHIAccess::IndirectArgumentRead), 20, 80};
            const auto Pass = Graph.AddPass("DrawParams", ERDGPassType::Graphics, P, [&](FRHICommandListImmediate& Parent, const FInstanceCullingDrawParams& Data) {
                const auto Native = GetMeshDrawCommandOverrideArgs(Data);
                using namespace RendererPrivate;
                const auto StorageBinding = [](const char* Name, uint32 Set, uint32 Slot, const char* Owner = "Scene") {
                    return FMaterialShaderBinding{.Name = Name, .OwnerName = Owner, .SetIndex = Set, .BindingIndex = Slot,
                        .Type = ERHIBindingType::BufferSRV, .RuntimeType = ERHIBindingType::BufferSRV,
                        .Scope = EShaderParameterBindingScope::Pass};
                };
                const std::array Reflected{StorageBinding("GPUSceneInstancePayloadData", 2, 1),
                    StorageBinding("GPUScenePrimitiveSceneData", 1, 3), StorageBinding("GPUSceneInstanceSceneData", 2, 7),
                    StorageBinding("GPUSceneInstanceIds", 1, 4, "InstanceCulling"),
                    FMaterialShaderBinding{.Name = "InstanceCullingDrawOffset", .OwnerName = "InstanceCulling",
                        .SetIndex = 1, .BindingIndex = 6, .Type = ERHIBindingType::UniformBuffer,
                        .RuntimeType = ERHIBindingType::UniformBuffer, .Scope = EShaderParameterBindingScope::Pass}};
                const FMaterialShaderBindingLayout Layout(Reflected, ResolveSurfaceBinding);
                for (auto Frequency : {EShaderFrequency::Vertex, EShaderFrequency::Fragment})
                {
                    const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(Frequency, FXxHash128{}));
                    FMeshDrawShaderBindings Bindings;
                    ASSERT_TRUE(PrepareCompiledSurfaceMaterial(Shader, Layout, {}, {}, {}, {}, Bindings,
                        ESurfaceBindingMode::MeshDrawCommand));
                    EXPECT_TRUE(Bindings.GetResources().empty());
                    ASSERT_EQ(Bindings.LateBindings.size(), 3u);
                    auto* Scene = Data.Scene.GetRHI();
                    ASSERT_NE(Scene, nullptr);
                    EXPECT_EQ(Scene->GetSize(), 0u);
                    EXPECT_EQ(UndeclaredScene.GetRHI(), nullptr);
                    EXPECT_EQ(UndeclaredView->GetRHI(), nullptr);
                    FMeshDrawCommandStateCache Batch;
                    FRHICommandList Recorder;
                    Recorder.SwitchPipeline(ERHIPipeline::Graphics);
                    constexpr auto SceneSlot = ERHIUniformBufferStaticSlot::Scene;
                    EXPECT_EQ(Parent.GetStaticUniformBuffer(SceneSlot).Uniform.GetReference(), Scene);
                    Recorder.SetStaticUniformBuffer(SceneSlot, Scene);
                    ASSERT_TRUE(Bindings.SetOnCommandList(Recorder, Batch.Vertex));
                    auto Prepared = FRHIShaderParameterBatch::Create(Shader, Batch.Vertex.Parameters);
                    ASSERT_TRUE(Prepared);
                    const auto Bound = Prepared->GetParameters();
                    ASSERT_EQ(Bound.size(), 3u);
                    const std::array DeclaredViews{Data.Scene->GPUSceneInstancePayloadData, Data.Scene->GPUScenePrimitiveSceneData, Data.Scene->GPUSceneInstanceSceneData};
                    const std::array<uint64, 3> Offsets{64, 32, 0}, Sizes{32, 48, 16};
                    for (size_t I = 0; I < Bound.size(); ++I) {
                        ASSERT_EQ(Bound[I].Resource->GetResourceType(), ERHIResourceType::ShaderResourceView);
                        auto* View = static_cast<FRHIShaderResourceView*>(Bound[I].Resource);
                        EXPECT_EQ(View->GetBuffer(), Ids.GetReference());
                        EXPECT_EQ(View, DeclaredViews[I]->GetRHI());
                        EXPECT_EQ(View->GetDesc().Buffer.Offset, Offsets[I]);
                        EXPECT_EQ(View->GetDesc().Buffer.Size, Sizes[I]);
                        EXPECT_EQ(Bound[I].SetIndex, Reflected[I].SetIndex);
                        EXPECT_EQ(Bound[I].BindingIndex, Reflected[I].BindingIndex);
                    }
                    constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
                    const auto CheckOffset = [&](FRHICommandList& List, FMeshDrawCommandStateCache& DrawCache,
                        TRDGUniformBufferRef<FInstanceIdShaderParameters> Stream, uint64 ByteOffset, uint32 Expected) {
                        ASSERT_TRUE(DrawCache.SelectInstanceIdUniform(List, Stream));
                        List.SetUniformBufferDynamicOffset(Slot, ByteOffset);
                        auto& Cache = DrawCache.Vertex;
                        EXPECT_EQ(List.GetStaticUniformBuffer(SceneSlot).Uniform.GetReference(), Scene);
                        ASSERT_TRUE(Bindings.SetOnCommandList(List, Cache));
                        ASSERT_TRUE(Bindings.SetOnCommandList(List, Cache));
                        EXPECT_TRUE(Cache.Changed.empty());
                        FRHIAlignedBufferRange Range;
                        uint32 Offset = 0;
                        ASSERT_TRUE(List.GetStaticUniformBuffer(Slot).ResolveStorageView(0, sizeof(uint32), Range, Offset));
                        EXPECT_EQ(Range.Buffer, Ids.GetReference());
                        EXPECT_EQ(Range.Offset + Offset, Expected);
                        EXPECT_EQ(Range.Offset + Range.Size, Stream->GPUSceneInstanceIds->GetRange().Offset + Stream->GPUSceneInstanceIds->GetRange().Size);
                    };
                    const auto Direct = Data.InstanceIds[Data.Direct];
                    const auto Generated = Data.InstanceIds[Data.Visible];
                    CheckOffset(Recorder, Batch, Direct, 0, 8);
                    CheckOffset(Recorder, Batch, Direct, 4, 12);
                    ASSERT_TRUE(Batch.SelectInstanceIdUniform(Recorder, Direct));
                    EXPECT_EQ(Recorder.GetStaticUniformBuffer(Slot).ByteOffset, 4u);
                    CheckOffset(Recorder, Batch, Direct, 0, 8);
                    CheckOffset(Recorder, Batch, Generated, 8, 24);
                    ASSERT_TRUE(Batch.SelectInstanceIdUniform(Recorder, Direct));
                    EXPECT_EQ(Recorder.GetStaticUniformBuffer(Slot).Uniform.GetReference(), Direct.GetRHI());
                    EXPECT_EQ(Recorder.GetStaticUniformBuffer(Slot).ByteOffset, 0u);
                    EXPECT_FALSE(Batch.SelectInstanceIdUniform(Recorder, Undeclared));
                    CheckOffset(Recorder, Batch, Data.InstanceIds[Data.Visible], Native.InstanceIdByteOffset, 16);
                    Recorder.SetStaticUniformBuffer(SceneSlot, nullptr);
                    EXPECT_FALSE(Bindings.SetOnCommandList(Recorder, Batch.Vertex));
                    EXPECT_EQ(Undeclared.GetRHI(), nullptr);
                    for (const uint64 Invalid : {2ull, 64ull, UINT64_MAX}) {
                        Recorder.SetUniformBufferDynamicOffset(Slot, Invalid);
                        FRHIAlignedBufferRange Range;
                        uint32 Offset = 0;
                        EXPECT_FALSE(Recorder.GetStaticUniformBuffer(Slot).ResolveStorageView(0, sizeof(uint32), Range, Offset));
                    }
                    // The invalid offsets above are recording-only probes.

                    Parent.SwitchPipeline(ERHIPipeline::Graphics);
                    Parent.BeginRenderPass({}, "ParallelSceneUniform");
                    Parent.SetStaticUniformBuffer(Slot, Data.InstanceIds[Data.Visible].GetRHI());
                    Parent.SetUniformBufferDynamicOffset(Slot, 12);
                    FParallelCommandListSet Workers(FSceneView{}, Parent);
                    std::atomic<uint32> BoundChildren{0};
                    for (int I = 0; I < 2; ++I) {
                        Workers.NewParallelCommandList("RecordSceneUniform", [&, I](FRHISubCommandList& Child) {
                            FMeshDrawCommandStateCache ChildState;
                            EXPECT_EQ(Data.Scene.GetRHI(), Scene);
                            EXPECT_EQ(DeclaredViews[0]->GetRHI(), Bound[0].Resource);
                            EXPECT_EQ(UndeclaredView->GetRHI(), nullptr);
                            EXPECT_FALSE(Child.GetStaticUniformBuffer(Slot).Uniform);
                            CheckOffset(Child, ChildState, I ? Generated : Direct, I * 4, I ? 20 : 8);
                            ++BoundChildren;
                            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                            while (BoundChildren.load() < 2 && std::chrono::steady_clock::now() < Deadline)
                                std::this_thread::yield();
                            EXPECT_EQ(BoundChildren.load(), 2u);
                            const auto& Binding = Child.GetStaticUniformBuffer(Slot);
                            EXPECT_EQ(Binding.Uniform.GetReference(), (I ? Generated : Direct).GetRHI());
                            EXPECT_EQ(Binding.ByteOffset, I * 4u);
                            Child.FinishRecording();
                        });
                    }
                    EXPECT_TRUE(Workers.Dispatch());
                    EXPECT_EQ(Parent.GetStaticUniformBuffer(Slot).Uniform.GetReference(), Data.InstanceIds[Data.Visible].GetRHI());
                    EXPECT_EQ(Parent.GetStaticUniformBuffer(Slot).ByteOffset, 12u);
                    Parent.EndRenderPass();
                }
                EXPECT_EQ(Native.InstanceIdByteOffset, 0u);
                EXPECT_EQ(Native.IndirectArgsBuffer, Arguments.GetReference());
                EXPECT_EQ(Native.IndirectArgsByteOffset, 20u);
                EXPECT_EQ(Native.IndirectArgsByteSize, 80u);
                const FInstanceCullingDrawParams EmptyParams;
                const auto Empty = GetMeshDrawCommandOverrideArgs(EmptyParams);
                EXPECT_EQ(Empty.InstanceIdByteOffset, 0u);
                EXPECT_FALSE(Empty.IndirectArgsBuffer);
            });
            Graph.MarkPassRoot(Pass, "Parameter boundary test");
            Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
        });
        FlushRenderingCommands();
    }

        TEST_F(FGPUSceneTests, MeshDrawStatisticsKeepCPUAndGPURequestsIndependentAndCancelFailedPasses)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FRDGBuilder Graph; Graph.Configure({.bEnablePassCulling = true});
            bool bDrawRecorded = false;
            std::array Expected{FRHIDrawIndexedIndirectArguments{3, 0, 0, 0, 0}};
            FMeshDrawCommandStatsManager Disabled;
            EXPECT_FALSE(Disabled.CollectStats()); EXPECT_FALSE(Disabled.CollectGPUVisibilityStats());
            EXPECT_FALSE(Disabled.CreatePassStats({}));
            FMeshDrawCommandStatsManager CPUOnly({.bDrawStats = true});
            EXPECT_TRUE(CPUOnly.CreatePassStats({})); EXPECT_FALSE(CPUOnly.CollectGPUVisibilityStats());
            EXPECT_FALSE(CPUOnly.QueueDrawRDGIndirectArgsReadback(Graph, {}, {}, {}, [] { return FGPUCullingVisibilityQuery::FInput{}; }));
            auto Buffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("StatsArgs", sizeof(Expected), 4, EBufferUsageFlags::SourceCopy));
            Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
            Executor.GetImmediateCommandList().Transition({Buffer.GetReference(), ERHIAccess::None, ERHIAccess::TransferRead});
            const auto Handle = Graph.RegisterExternalBuffer(Buffer, "StatsArgs", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
            const auto Producer = RDGTest::AddPass(Graph, "DrawProducer", ERDGPassType::Copy, RDGTest::FEmpty{},
                [&](FRHICommandListImmediate&) { bDrawRecorded = true; });
            std::shared_ptr<const FGPUCullingVisibilityQuery> Query;
            {
                FMeshDrawCommandStatsManager GPUOnly({.bGPUVisibility = true});
                EXPECT_FALSE(GPUOnly.CreatePassStats({})); EXPECT_FALSE(GPUOnly.CollectStats());
                Query = GPUOnly.QueueDrawRDGIndirectArgsReadback(Graph, {}, {Handle, 0, sizeof(Expected)}, Producer, [&] { EXPECT_TRUE(bDrawRecorded); return FGPUCullingVisibilityQuery::FInput{}; });
                ASSERT_TRUE(Query); EXPECT_EQ(Query->GetState(), ERHIGPUReadbackState::Pending);
            }
            Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
            EXPECT_EQ(Query->GetState(), ERHIGPUReadbackState::Canceled);
            EXPECT_FALSE(Query->GetCounts());
            EXPECT_EQ(Graph.GetPasses().size(), 2u);
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, PassSetRequiresMatchingSubmissionEvenWithinOneScene)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FMeshDrawCommandPassSet Resolved;
            const auto GPU = (*Scene)->GPUScene;
            auto Submission = std::make_shared<FGPUSceneDynamicContext>(GPU);
            auto Other = std::make_shared<FGPUSceneDynamicContext>(GPU);
            std::array<FDynamicMeshBatch, 1> Rows{};
            ASSERT_TRUE(BindBatches(Resolved.GPUSceneView, *Submission, 0, Rows));
            ASSERT_EQ(Resolved.GPUSceneView.Context, Submission.get());
            FRDGBuilder DomainGraph;
            EXPECT_FALSE(SetupMeshDrawCommands(DomainGraph, Resolved, *Other, false, 1));
            EXPECT_TRUE(SetupMeshDrawCommands(DomainGraph, Resolved, *Submission, false, 1));

            FMeshDrawCommandPassSet MissingOwner;
            EXPECT_FALSE(SetupMeshDrawCommands(DomainGraph, MissingOwner, *Submission, false, 1));
            EXPECT_FALSE(MissingOwner.GPUSceneView.MatchesSubmission(*Submission));
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, DynamicGenerationPrecedesPassSortAndDoesNotBlockAnotherPass)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("DynamicPassSetup", [](FRHICommandListImmediate&) {
			const FGraphicsMinimalPipelineStateInitializer State{{.VertexDeclaration = new FTestMeshDeclaration}};
			const auto Pipeline = AcquirePersistentPipelineState(State);
			FMeshDrawCommand Command;
			Command.CachedPipelineId = Pipeline.GetId();
			Command.bFinalized = Command.bCached = true;
			FGPUSceneDynamicContext Submission;
			FRDGBuilder Graph;
			FParallelMeshDrawCommandPass Pass, Empty;
			Pass.AddCachedMeshDrawCommand(Command, {}, Pass.AddInstance({.SceneData = {0}, .Metadata = {.BasePass = EMeshBasePass::Translucent}}));
			Tasks::FTaskEvent Gate("Test.ReleaseDynamicGeneration");
			Pass.DispatchPassSetup(2, [&Pass, Gate, State, Dynamic = Command]() mutable {
				EXPECT_TRUE(Gate.Wait(5.0));
				Dynamic.bCached = false;
				AddTestMeshDrawCommand(Pass, Dynamic, State, Pass.AddInstance({.SceneData = {1}}));
			});
			// A second dispatch must fail even while generation blocks the first continuation.
			EXPECT_TRUE(Pass.DispatchInstanceSetup(Graph, Submission, false, 2));
			EXPECT_FALSE(Pass.DispatchInstanceSetup(Graph, Submission, true, 2));
			Empty.DispatchPassSetup(1, [] {});
			EXPECT_TRUE(Empty.DispatchInstanceSetup(Graph, Submission, false, 2));
			Empty.WaitForSetupTask();
			EXPECT_FALSE(Empty.DispatchInstanceSetup(Graph, Submission, false, 2));
			EXPECT_EQ(Empty.GetMaxNumDraws(), 0u);
			EXPECT_FALSE(Pass.GetSetupTask().IsCompleted());
			EXPECT_EQ(Pass.GetMaxNumDraws(), 3u);
			Gate.Trigger();
			const auto Draws = Pass.GetMeshDrawCommands();
			ASSERT_EQ(Draws.size(), 2u);
			EXPECT_EQ(Pass.GetMaxNumDraws(), 2u);
			EXPECT_EQ(Draws.front().BasePass, EMeshBasePass::Opaque);
			EXPECT_EQ(Draws.back().Command, &Command);
			EXPECT_EQ(Pass.GetInstances().front().SceneData.InstanceId, 1u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, RegistrationDefersReceiverWaitAndGBufferLeavesCascadesPending)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("InstanceAdmission", [](FRHICommandListImmediate&) {
			constexpr auto Base = EMeshPipelinePass::GBuffer;
			constexpr auto Depth = EMeshPipelinePass::ShadowDepth;
			FGPUSceneDynamicContext Submission;
			FSceneUniformBuffer SceneUniforms;
			FInstanceCullingResources Resources;
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			FMeshDrawCommandPassSet Receivers[2], Cascades[2];
			FInstanceCullingDrawParams Colors[2], Shadows[2];
			FInstanceCullingTelemetry Stats;
			FRDGBuilder Graph;
			FInstanceCullingManager Manager(Graph, SceneUniforms, Resources);
			Tasks::FTaskEvent LastReceiver("Test.LastReceiver"), LastCascade("Test.LastCascade");
			// Hold completion at the consumer boundary, even if setup later admits no GPU work.
			auto Register = [&](FMeshDrawCommandPassSet& Draws, EMeshPipelinePass Type,
				const Tasks::FTaskEvent* Gate) {
				ASSERT_TRUE(Draws.GPUSceneView.Bind(Submission, 0));
				auto& Pass = Draws.Get(Type);
				Pass.AddCachedMeshDrawCommand(Command, {}, Pass.AddInstance({.SceneData = {0}}));
				ASSERT_TRUE(SetupMeshDrawCommands(Graph, Draws, Submission, false, 1,
					Manager.CreateContext(Manager.RegisterView(FSceneView{}), Type)));
				if (Gate) FMeshDrawCommandPassTestAccess::DelaySetup(Pass, *Gate);
				ASSERT_TRUE(Manager.RegisterPass(Pass, Stats, false));
				EXPECT_FALSE(Manager.RegisterPass(Pass, Stats, false));
			};
			Register(Receivers[0], Base, nullptr);
			Register(Cascades[0], Depth, nullptr);
			Register(Receivers[1], Base, &LastReceiver);
			Register(Cascades[1], Depth, &LastCascade);
			// A direct consumer needs no batch sizes, even from a peer in the same phase.
			FParallelMeshDrawCommandPass Direct(Base);
			Direct.AddCachedMeshDrawCommand(Command, {}, Direct.AddInstance({.SceneData = {0}}));
			Direct.DispatchPassSetup();
			ASSERT_TRUE(Direct.DispatchInstanceSetup(Graph, Submission, false, 1));
			FInstanceCullingDrawParams DirectOutput;
			EXPECT_TRUE(Direct.BuildRenderingCommands(Graph, DirectOutput));
			EXPECT_TRUE(DirectOutput.InstanceIds[DirectOutput.Direct].operator->());
			EXPECT_FALSE(Receivers[1].Get(Base).GetSetupTask().IsCompleted());
			LastReceiver.Trigger();
			EXPECT_TRUE(Manager.SealPhase(Base));
			EXPECT_FALSE(Manager.SealPhase(Base));
			FParallelMeshDrawCommandPass Late(Base);
			Late.DispatchPassSetup();
			ASSERT_TRUE(Late.DispatchInstanceSetup(Graph, Submission, false, 1,
				Manager.CreateContext(Manager.RegisterView(FSceneView{}), Base)));
			EXPECT_FALSE(Manager.RegisterPass(Late, Stats, false));
			FInstanceCullingDrawParams Unused;
			EXPECT_FALSE(Late.BuildRenderingCommands(Graph, Unused));
			EXPECT_TRUE(Manager.SealPhase(EMeshPipelinePass::Forward));
			for (uint32 I = 0; I < 2; ++I)
				ASSERT_TRUE(Receivers[I].Get(Base).BuildRenderingCommands(Graph, Colors[I]));
			for (const auto& Color : Colors) EXPECT_TRUE(Color.InstanceIds[Color.Direct].operator->());
			EXPECT_FALSE(Cascades[1].Get(Depth).GetSetupTask().IsCompleted());
			for (const auto& Shadow : Shadows) EXPECT_FALSE(Shadow.InstanceIds[Shadow.Direct].operator->());
			LastCascade.Trigger();
			ASSERT_TRUE(Manager.SealPhase(Depth));
			for (uint32 I = 0; I < 2; ++I)
				ASSERT_TRUE(Cascades[I].Get(Depth).BuildRenderingCommands(Graph, Shadows[I]));
			for (const auto& Shadow : Shadows) EXPECT_TRUE(Shadow.InstanceIds[Shadow.Direct].operator->());
			EXPECT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, GBufferUploadsDirectIdsBeforeSameViewTranslucencySetupCompletes)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("PassLocalIds", [&](FRHICommandListImmediate&) {
			FRDGBuilder Graph;
			FGPUSceneDynamicContext Submission;
			FMeshDrawCommandPassSet Receiver;
			ASSERT_TRUE(Receiver.GPUSceneView.Bind(Submission, 0));
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			auto& Base = Receiver.Get(EMeshPipelinePass::GBuffer);
			auto& Later = Receiver.Get(EMeshPipelinePass::SortedTranslucency);
			Base.AddCachedMeshDrawCommand(Command, {}, Base.AddInstance({.SceneData = {0}}));
			Later.AddCachedMeshDrawCommand(Command, {}, Later.AddInstance({.SceneData = {1}, .Metadata = {.BasePass = EMeshBasePass::Translucent}}));
			FSceneUniformBuffer SceneUniforms;
			FInstanceCullingResources Resources;
			FInstanceCullingManager Manager(Graph, SceneUniforms, Resources);
			FInstanceCullingTelemetry Stats;
			FInstanceCullingDrawParams GBuffer, Translucency;
			auto Context = Manager.CreateContext(Manager.RegisterView(FSceneView{}), Base.GetPass());
			DispatchPassSetup(Receiver);
			EXPECT_FALSE(Later.DispatchInstanceSetup(Graph, Submission, false, 2, std::move(Context)));
			ASSERT_TRUE(Context);
			FRDGBuilder Foreign;
			EXPECT_FALSE(Base.DispatchInstanceSetup(Foreign, Submission, false, 2, std::move(Context)));
			ASSERT_TRUE(Context);
			ASSERT_TRUE(Base.DispatchInstanceSetup(Graph, Submission, false, 2, std::move(Context)));
			ASSERT_TRUE(Later.DispatchInstanceSetup(Graph, Submission, false, 2));
			EXPECT_FALSE(Context);
			EXPECT_TRUE(Base.GetInstanceCullingContext().UsesGeneratedIds());
			EXPECT_EQ(Later.GetInstanceCullingContext().GetPass(), Later.GetPass());
			EXPECT_FALSE(Later.GetInstanceCullingContext().UsesGeneratedIds());
			EXPECT_FALSE(Later.GetInstanceCullingContext().ObservesVisibility());
			EXPECT_EQ(Later.GetInstanceCullingContext().GetCullingBufferBytes(), 0u);
			ASSERT_TRUE(Manager.RegisterPass(Base, Stats, false));
			EXPECT_FALSE(Base.BuildRenderingCommands(Graph, GBuffer));
			Tasks::FTaskEvent Gate("Test.ReleaseTranslucency");
			FMeshDrawCommandPassTestAccess::DelaySetup(Later, Gate);
			EXPECT_TRUE(Manager.SealPhase(Base.GetPass()));
			ASSERT_TRUE(Base.BuildRenderingCommands(Graph, GBuffer));
			EXPECT_FALSE(Base.BuildRenderingCommands(Graph, GBuffer));
			EXPECT_FALSE(Later.GetSetupTask().IsCompleted());
			Gate.Trigger();
			EXPECT_EQ(Stats.GPUCullingNoEligibleGroupViews, 1u);
			ASSERT_TRUE(GBuffer.InstanceIds[GBuffer.Direct].operator->());
			ASSERT_TRUE(Later.BuildRenderingCommands(Graph, Translucency));
			ASSERT_TRUE(Translucency.InstanceIds[Translucency.Direct].operator->());
			EXPECT_NE(GBuffer.InstanceIds[GBuffer.Direct]->GPUSceneInstanceIds->GetBuffer(),
				Translucency.InstanceIds[Translucency.Direct]->GPUSceneInstanceIds->GetBuffer());
			EXPECT_EQ(Base.GetMeshDrawCommands().front().PrimitiveIdBufferOffset, 0u);
			EXPECT_EQ(Later.GetMeshDrawCommands().front().PrimitiveIdBufferOffset, 0u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, ShadowDirectIdsFollowUnsortedCommandOrder)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("ShadowIds", [](FRHICommandListImmediate&) {
			FRDGBuilder Graph;
			FGPUSceneDynamicContext Submission;
			FMeshDrawCommandPassSet Cascade;
			ASSERT_TRUE(Cascade.GPUSceneView.Bind(Submission, 0));
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			auto& Shadow = Cascade.Get(EMeshPipelinePass::ShadowDepth);
			Shadow.AddCachedMeshDrawCommand(Command, {}, Shadow.AddInstance({.SceneData = {0}, .Metadata = {.BasePass = EMeshBasePass::Masked}}));
			Shadow.AddCachedMeshDrawCommand(Command, {}, Shadow.AddInstance({.SceneData = {1}, .Metadata = {.BasePass = EMeshBasePass::Opaque}}));
			ASSERT_TRUE(SetupMeshDrawCommands(Graph, Cascade, Submission, false, 2));
			FInstanceCullingDrawParams Params;
			ASSERT_TRUE(Shadow.BuildRenderingCommands(Graph, Params));
			ASSERT_TRUE(Params.InstanceIds[Params.Direct].operator->());
			EXPECT_EQ(Params.InstanceIds[Params.Direct]->GPUSceneInstanceIds->GetBuffer()->GetDesc().Size, 2u * sizeof(uint32));
			const auto& Draws = Shadow.GetMeshDrawCommands();
			ASSERT_EQ(Draws.size(), 2u);
			EXPECT_EQ(Draws[0].BasePass, EMeshBasePass::Masked);
			EXPECT_EQ(Draws[0].PrimitiveIdBufferOffset, 0u);
			EXPECT_EQ(Draws[1].PrimitiveIdBufferOffset, 1u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, SkyAndForwardOwnIndependentInstanceStreams)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("ForwardIds", [](FRHICommandListImmediate&) {
			FRDGBuilder Graph;
			FGPUSceneDynamicContext Submission;
			FMeshDrawCommandPassSet Receiver;
			ASSERT_TRUE(Receiver.GPUSceneView.Bind(Submission, 0));
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			auto& Sky = Receiver.Get(EMeshPipelinePass::Sky);
			auto& Forward = Receiver.Get(EMeshPipelinePass::Forward);
			Sky.AddCachedMeshDrawCommand(Command, {}, Sky.AddInstance({.SceneData = {0}, .Metadata = {.InstanceCount = 2}}));
			Forward.AddCachedMeshDrawCommand(Command, {}, Forward.AddInstance({.SceneData = {1}}));
			DispatchPassSetup(Receiver);
			ASSERT_TRUE(Forward.DispatchInstanceSetup(Graph, Submission, false, 2));
			EXPECT_EQ(Sky.GetMeshDrawCommands().front().PrimitiveIdBufferOffset, INDEX_NONE_U32);
			ASSERT_TRUE(Sky.DispatchInstanceSetup(Graph, Submission, false, 2));
			EXPECT_FALSE(Forward.DispatchInstanceSetup(Graph, Submission, false, 2));
			FInstanceCullingDrawParams SkyParams, ForwardParams;
			FRDGBuilder Foreign;
			EXPECT_FALSE(Sky.BuildRenderingCommands(Foreign, SkyParams));
			ASSERT_TRUE(Sky.BuildRenderingCommands(Graph, SkyParams));
			const auto First = SkyParams.InstanceIds[SkyParams.Direct].operator->();
			EXPECT_FALSE(Sky.BuildRenderingCommands(Graph, SkyParams));
			EXPECT_EQ(SkyParams.InstanceIds[SkyParams.Direct].operator->(), First);
			ASSERT_TRUE(Forward.BuildRenderingCommands(Graph, ForwardParams));
			ASSERT_TRUE(SkyParams.InstanceIds[SkyParams.Direct].operator->());
			ASSERT_TRUE(ForwardParams.InstanceIds[ForwardParams.Direct].operator->());
			EXPECT_EQ(SkyParams.InstanceIds[SkyParams.Direct]->GPUSceneInstanceIds->GetBuffer()->GetDesc().Size, 2u * sizeof(uint32));
			EXPECT_EQ(ForwardParams.InstanceIds[ForwardParams.Direct]->GPUSceneInstanceIds->GetBuffer()->GetDesc().Size, sizeof(uint32));
			EXPECT_EQ(Sky.GetMeshDrawCommands().front().PrimitiveIdBufferOffset, 0u);
			EXPECT_EQ(Forward.GetMeshDrawCommands().front().PrimitiveIdBufferOffset, 0u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, InstanceIdUploadsRetainPendingReadersAndSkipCulledWrites)
	{
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& Commands = Executor.GetImmediateCommandList();
			auto GPU = CreateRenderResource<FGPUScene>();
			FGPUSceneDynamicContext Context{GPU};
			const std::array<uint32, 3> A{1, 2, 3}, B{4, 5, 6};
			auto Upload = [&](const auto& Values) {
				FBufferRHIRef Result;
				FRDGBuilder Graph;
				Graph.Configure({.bEnablePassCulling = true});
				Context.UploadInstanceIds(Graph, A); // No consumer.
				auto Source = Values;
				const auto IDs = Context.UploadInstanceIds(Graph, Source);
				Source.fill(0);
				Graph.QueueBufferExtraction(IDs, &Result, ERHIAccess::GraphicsShaderRead);
				Graph.Execute(Commands, &Allocator);
				Context.RegisterGraphUse(Graph);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				return Result;
			};
			Backend.bCompleteImmediately = false;
			const auto First = Upload(A);
			const auto Second = Upload(B);
			for (const auto& Signal : Backend.Signals) EXPECT_TRUE(Backend.Timeline.ObserveCompleted(Signal));
			Backend.bCompleteImmediately = true;
			ASSERT_TRUE(First);
			ASSERT_TRUE(Second);
			EXPECT_NE(First, Second);
			GPU->ReleaseRHI();
			const auto& Bytes = static_cast<FSceneBuffer*>(First.GetReference())->Bytes;
			EXPECT_TRUE(std::ranges::equal(Bytes, std::as_bytes(std::span(A))));
			EXPECT_EQ(GPU->GetStatistics().InstanceIdBufferCreates, 2u);
			EXPECT_EQ(GPU->GetStatistics().InstanceIdUploadBytes, sizeof(A) + sizeof(B));
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, CachedBucketsRespectCommandStateAndPerViewBias)
	{
		using namespace RendererPrivate;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& Commands = Executor.GetImmediateCommandList();
			FGraphicsMinimalPipelineStateInitializer AInitializer; AInitializer.VertexDeclaration = new FTestMeshDeclaration;
			auto A = AcquirePersistentPipelineState(AInitializer);
			auto BInitializer = AInitializer; BInitializer.VertexDeclaration = new FTestMeshDeclaration;
			auto B = AcquirePersistentPipelineState(BInitializer);
			FMeshDrawCommand First; First.CachedPipelineId = A.GetId(); First.bFinalized = true;
			First.DrawParameters = FRHIDrawIndexedArguments{3, 1, 2, -3, 17};
			First.VertexStreams.push_back({0, nullptr, 12, 32});
			auto Second = First; Second.CachedPipelineId = B.GetId();
			EXPECT_TRUE(First.MatchesForDynamicInstancing(Second));
			EXPECT_EQ(First.GetDynamicInstancingHash(), Second.GetDynamicInstancingHash());
			const auto ExpectDistinct = [&](FGraphicsMinimalPipelineStateInitializer State) {
				const auto Owner = AcquirePersistentPipelineState(State);
				auto Other = First;
				Other.CachedPipelineId = Owner.GetId();
				EXPECT_NE(First.CachedPipelineId, Other.CachedPipelineId);
				EXPECT_FALSE(First.MatchesForDynamicInstancing(Other));
			};
			auto Variant = AInitializer;
			Variant.PrimitiveTopology = EGeometryTopology::LineList;
			ExpectDistinct(Variant);
			Variant = AInitializer;
			Variant.Depth.bEnableWrite = !Variant.Depth.bEnableWrite;
			ExpectDistinct(Variant);
			Variant = AInitializer;
			Variant.ColorBlends[0] = FRHIColorBlendState::StraightAlpha();
			const auto Retired = AcquirePersistentPipelineState(Variant).GetId();
			EXPECT_FALSE(Retired.Resolve());
			ExpectDistinct(Variant);
			auto Different = Second; Different.VertexStreams[0].Offset++;
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			Different = Second;
			std::get<FRHIDrawIndexedArguments>(Different.DrawParameters).IndexCount++;
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			Different = Second; Different.DepthBias[0] = 1.f;
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			Different = Second; Different.FragmentBindings.Parameters.push_back({.BindingIndex = 2, .Offset = 16});
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			BInitializer = AInitializer;
			auto& Raster = BInitializer.Rasterizer;
			Raster.FrontFace = Raster.FrontFace == ERHIFrontFace::Clockwise ? ERHIFrontFace::CounterClockwise : ERHIFrontFace::Clockwise;
			B = AcquirePersistentPipelineState(BInitializer); Second.CachedPipelineId = B.GetId();
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Second));
			First.bCached = true;

			FMeshDrawCommandPassSet Resolved;
			FGPUSceneDynamicContext Submission;
			ASSERT_TRUE(Resolved.GPUSceneView.Bind(Submission, 0));
			auto& Pass = Resolved.Get(EMeshPipelinePass::Forward);
			for (uint32 Index = 0; Index < 5; ++Index)
			{
				const std::array Bias{Index == 2 ? 1.f : 0.f, 0.f, 0.f};
				const auto Input = Pass.AddInstance({.SceneData = {Index},
					.Metadata = {.BasePass = Index == 4 ? EMeshBasePass::Translucent : EMeshBasePass::Opaque,
						.bSupportsDynamicInstancing = Index != 4}});
				Pass.AddCachedMeshDrawCommand(First, Bias, Input, 0);
			}
			FRDGBuilder SetupGraph;
			ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Resolved, Submission, true, 5));
			FInstanceCullingDrawParams Params;
			ASSERT_TRUE(Pass.BuildRenderingCommands(SetupGraph, Params));
			const auto Visible = Pass.GetMeshDrawCommands();
			ASSERT_EQ(Visible.size(), 4u);
			EXPECT_EQ(Visible[0].NumInstances, 2u);
			EXPECT_EQ(Visible[0].InstanceIdStream, FInstanceCullingDrawParams::Direct);
			EXPECT_EQ(Visible[1].DepthBias[0], 1.f);
			EXPECT_EQ(Visible[3].BasePass, EMeshBasePass::Translucent);
			FBufferRHIRef Extracted;
			SetupGraph.QueueBufferExtraction(Params.InstanceIds[Params.Direct]->GPUSceneInstanceIds->GetBuffer(), &Extracted, ERHIAccess::GraphicsShaderRead);
			SetupGraph.Execute(Commands, &Allocator);
			ASSERT_TRUE(Extracted);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto& Bytes = static_cast<FSceneBuffer*>(Extracted.GetReference())->Bytes;
			ASSERT_GE(Bytes.size(), 2 * sizeof(uint32));
			std::array<uint32, 2> Ids; std::memcpy(Ids.data(), Bytes.data(), sizeof(Ids));
			EXPECT_EQ(Ids, (std::array<uint32, 2>{0, 1}));
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, UnbucketedDynamicDrawsStaySeparateAndPreserveInstanceIds)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            auto& Commands = Executor.GetImmediateCommandList();
            const FGraphicsMinimalPipelineStateInitializer State{{.VertexDeclaration = new FTestMeshDeclaration}};
            FMeshDrawCommand Command;
            Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
            FMeshDrawCommandPassSet Resolved;
            auto Submission = std::make_shared<FGPUSceneDynamicContext>();
            ASSERT_TRUE(Resolved.GPUSceneView.Bind(*Submission, 0));
            auto& Pass = Resolved.Get(EMeshPipelinePass::Forward);
            for (uint32 Index = 0; Index < 6; ++Index)
            {
                if (Index == 1) continue;
                AddTestMeshDrawCommand(Pass, Command, State, Pass.AddInstance({.SceneData = {Index},
                    .Metadata = {.bSupportsDynamicInstancing = true}}));
            }
            FRDGBuilder SetupGraph;
            ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Resolved, *Submission, true, 6));
            FInstanceCullingDrawParams Params;
            ASSERT_TRUE(Pass.BuildRenderingCommands(SetupGraph, Params));
            ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 5u);
            for (const auto& Draw : Pass.GetMeshDrawCommands())
            {
                EXPECT_EQ(Draw.StateBucketId, INDEX_NONE);
                EXPECT_EQ(Draw.NumSourceDraws, 1u);
            }
			FSceneUniformBuffer SceneUniforms;
			FInstanceCullingResources CullingResources;
			FInstanceCullingManager Manager(SetupGraph, SceneUniforms, CullingResources);
			auto Culling = Manager.CreateContext(Manager.RegisterView(FSceneView{}), EMeshPipelinePass::Forward);
			FInstanceCullingAdmissionDiagnostics Diagnostics;
			auto CullingCommands = FMeshCommandOneFrameArray(Pass.GetMeshDrawCommands().begin(), Pass.GetMeshDrawCommands().end());
            EXPECT_FALSE(Culling->SetupDrawCommands(CullingCommands, Pass.GetInstances(),
                Submission.get(), &Diagnostics));
			EXPECT_EQ(Diagnostics.IncompatibleCandidates, 0u);
            const std::weak_ptr<FGPUSceneDynamicContext> OwnerLife = Submission;
            Resolved.GPUSceneView = {};
            FBufferRHIRef Extracted;
            SetupGraph.QueueBufferExtraction(Params.InstanceIds[Params.Direct]->GPUSceneInstanceIds->GetBuffer(), &Extracted, ERHIAccess::GraphicsShaderRead);
            SetupGraph.Execute(Commands, &Allocator);
            ASSERT_TRUE(Submission->RegisterGraphUse(SetupGraph));
            Submission.reset();
            EXPECT_TRUE(OwnerLife.expired());
            ASSERT_TRUE(Extracted);
            Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
            const auto& Bytes = static_cast<FSceneBuffer*>(Extracted.GetReference())->Bytes;
            std::array<uint32, 5> Ids;
            ASSERT_GE(Bytes.size(), sizeof(Ids));
            std::memcpy(Ids.data(), Bytes.data(), sizeof(Ids));
            EXPECT_EQ(Ids, (std::array<uint32, 5>{0, 2, 3, 4, 5}));
            const auto* Data = Pass.GetMeshDrawCommands().data();
            EXPECT_EQ(Resolved.Get(EMeshPipelinePass::Forward).GetMeshDrawCommands().data(), Data);
            const auto OldFrame = GRenderFrameCounterRenderThread;
            ++GRenderFrameCounterRenderThread;
            const auto Expired = Pass.Draw(Commands);
            EXPECT_FALSE(Expired.bComplete); EXPECT_EQ(Expired.NativeSubmissions, 0u);
            GRenderFrameCounterRenderThread = OldFrame;
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, StaticSelectionRequiresLiveSourceAndPreservesInstanceStreamOffsets)
	{
		using namespace RendererPrivate;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 1);
		EnqueueRenderCommand("StaticSourceSelection", [&](FRHICommandListImmediate&) {
			using P = EMeshPipelinePass;
			auto& Owner = *World.GetPrimitiveSceneInfos().front();
			const auto List = Owner.GetStaticMeshes();
			const auto Declaration = MakeRefCount<FTestMeshDeclaration>();
			Declaration->Elements[0] = FVertexElement(1, 0, EVertexElementType::Float4, 0, 16,
				FRHIVertexElementIdentity::EInputRate::Instance);
			const auto Instanced = AcquirePersistentPipelineState({{.VertexDeclaration = Declaration}});
			const auto Plain = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			const auto Publish = [&](P Pass, uint32 FirstInstance) {
				const auto& Id = Pass == P::Forward ? Plain : Instanced;
				FMeshDrawCommand Draw;
				Draw.bCached = Draw.bFinalized = true;
				Draw.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, FirstInstance};
				return FCachedCommandTestAccess::Store(Owner, Id, std::move(Draw), {.Pass = Pass});
			};
			const auto Select = [&](P Pass) { return World.SelectStaticCommand(Owner, *List, 0, Pass); };
			const auto Mask = MeshPassMask(P::Forward) | MeshPassMask(P::ShadowDepth);
			FCachedCommandTestAccess::Prepare(Owner, Mask);
			const auto Depth = Publish(P::ShadowDepth, 17);
			const auto Color = Publish(P::Forward, 0);
			ASSERT_TRUE(Depth && Color);
			EXPECT_EQ(Depth.StateBucketId, INDEX_NONE);
			EXPECT_NE(Color.StateBucketId, INDEX_NONE);
			EXPECT_EQ(Select(P::ShadowDepth).Source, Depth);
			EXPECT_EQ(Select(P::Forward).Source, Color);
			EXPECT_FALSE(Select(P::GBuffer).Command);
			EXPECT_FALSE(Select(P::Num).Command);
			EXPECT_FALSE(World.SelectStaticCommand(Owner, *List, INDEX_NONE_U32, P::Forward).Command);
			for (uint32 Offset : {17u, 23u})
			{
				if (Offset != 17)
				{
					FCachedCommandTestAccess::Prepare(Owner, Mask);
					EXPECT_FALSE(Select(P::Forward).Command);
					ASSERT_TRUE(Publish(P::ShadowDepth, Offset));
					ASSERT_TRUE(Publish(P::Forward, 0));
				}
				const auto Draw = Select(P::ShadowDepth);
				ASSERT_TRUE(Draw.Command);
				EXPECT_EQ(std::get<FRHIDrawIndexedArguments>(Draw.Command->DrawParameters).FirstInstance, Offset);
				EXPECT_TRUE(Select(P::Forward).Command);
			}
			Owner.AddStaticMeshes();
			EXPECT_FALSE(Select(P::Forward).Command);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, StaticPassDestinationsAreLocalAndRejectIncompleteSources)
	{
		using namespace RendererPrivate;
		using P = EMeshPipelinePass;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 2);
		EnqueueRenderCommand("StaticPassDestinations", [&](FRHICommandListImmediate&) {
			auto& A = *World.GetPrimitiveSceneInfos()[0];
			auto& B = *World.GetPrimitiveSceneInfos()[1];
			const auto Id = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			const auto Publish = [&](FPrimitiveSceneInfo& Owner, P Pass, uint32 First, uint32 Count) {
				FMeshDrawCommand Draw;
				Draw.bCached = Draw.bFinalized = true;
				Draw.DrawParameters = FRHIDrawIndexedArguments{3, Count, 0, 0, First};
				return FCachedCommandTestAccess::Store(Owner, Id, std::move(Draw), {.Pass = Pass});
			};
			const auto Select = [&](FPrimitiveSceneInfo& Owner, P Pass) {
				return World.SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, Pass).Command;
			};
			const auto Mask = MeshPassMask(P::Forward) | MeshPassMask(P::ShadowDepth) | MeshPassMask(P::GBuffer);
			FCachedCommandTestAccess::Prepare(A, Mask);
			const auto GBuffer = Publish(A, P::GBuffer, 17, 1);
			const auto Forward = Publish(A, P::Forward, 17, 1);
			ASSERT_TRUE(GBuffer && Forward);
			EXPECT_EQ(GBuffer.CommandIndex, INDEX_NONE);
			EXPECT_EQ(GBuffer.StateBucketId, Forward.StateBucketId);
			EXPECT_NE(Select(A, P::GBuffer), Select(A, P::Forward));
			EXPECT_FALSE(Select(A, P::ShadowDepth));

			// A cached draw replays its original instance offset.
			FCachedCommandTestAccess::Prepare(B, MeshPassMask(P::Forward));
			const auto Other = Publish(B, P::Forward, 23, 1);
			EXPECT_NE(Forward.StateBucketId, Other.StateBucketId);
			const auto* First = Select(A, P::Forward);
			const auto* Second = Select(B, P::Forward);
			ASSERT_TRUE(First && Second);
			EXPECT_FALSE(First->MatchesForDynamicInstancing(*Second));
			EXPECT_EQ(std::get<FRHIDrawIndexedArguments>(Second->DrawParameters).FirstInstance, 23u);
			FCachedCommandTestAccess::Prepare(B, MeshPassMask(P::Forward));
			EXPECT_EQ(Publish(B, P::Forward, 17, 1), Forward);
			EXPECT_EQ(Select(B, P::Forward), First);
			FCachedCommandTestAccess::Prepare(A, Mask);
			EXPECT_FALSE(Select(A, P::GBuffer));
			ASSERT_TRUE(Publish(A, P::GBuffer, 17, 1));
			const auto Direct = Publish(A, P::Forward, 17, 2);
			const auto Shadow = Publish(A, P::ShadowDepth, 23, 2);
			ASSERT_TRUE(Direct && Shadow);
			EXPECT_EQ(Direct.CommandIndex, Shadow.CommandIndex);
			EXPECT_EQ(Direct.StateBucketId, INDEX_NONE);
			EXPECT_NE(Select(A, P::Forward), Select(A, P::ShadowDepth));
			EXPECT_EQ(Select(B, P::Forward), First);
			A.RemoveCachedMeshDrawCommands();
			EXPECT_FALSE(Select(A, P::Forward));
			EXPECT_EQ(Select(B, P::Forward), First);
			World.ResetCachedMeshDrawCommands();
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, NonIndexedStoragePreservesInstanceOffsetAndRejectsIncompatibleDraws)
	{
		using namespace RendererPrivate;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 2);
		EnqueueRenderCommand("NonIndexedStorage", [&](FRHICommandListImmediate&) {
			auto& A = *World.GetPrimitiveSceneInfos()[0];
			auto& B = *World.GetPrimitiveSceneInfos()[1];
			const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			constexpr auto Pass = EMeshPipelinePass::Forward;
			const auto Publish = [&](FPrimitiveSceneInfo& Owner, FMeshDrawCommand Draw) {
				FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(Pass));
				FCachedCommandTestAccess::Store(Owner, Pipeline, std::move(Draw));
				return World.SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, Pass).Command;
			};
			FMeshDrawCommand Draw;
			Draw.bCached = Draw.bFinalized = true;
			Draw.DrawParameters = FRHIDrawArguments{3, 1, 2, 17};
			const auto* First = Publish(A, Draw);
			ASSERT_TRUE(First);
			auto& Args = std::get<FRHIDrawArguments>(Draw.DrawParameters);
			Args.FirstInstance = 23;
			const auto* Offset = Publish(B, Draw);
			ASSERT_TRUE(Offset);
			EXPECT_NE(First, Offset);
			EXPECT_EQ(std::get<FRHIDrawArguments>(Offset->DrawParameters).FirstInstance, 23u);
			EXPECT_FALSE(First->MatchesForDynamicInstancing(*Offset));
			Args.FirstVertex++;
			const auto* Different = Publish(B, Draw);
			ASSERT_TRUE(Different);
			EXPECT_FALSE(First->MatchesForDynamicInstancing(*Different));
			Draw.DrawParameters = FRHIDrawIndexedArguments{3, 1, 2, 0, 17};
			const auto* Indexed = Publish(B, Draw);
			ASSERT_TRUE(Indexed);
			EXPECT_FALSE(First->MatchesForDynamicInstancing(*Indexed));
			Draw.DrawParameters = First->DrawParameters;
			EXPECT_EQ(Publish(B, Draw), First);

			// Indirect arguments are absent from the candidate hash and disallow even a same-command run.
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Args", 64, 4, EBufferUsageFlags::DrawIndirect));
			Draw.IndirectArgs = Buffer.GetReference();
			const auto* Indirect = Publish(B, Draw);
			ASSERT_TRUE(Indirect);
			EXPECT_NE(First, Indirect);
			EXPECT_FALSE(First->MatchesForDynamicInstancing(*Indirect));
			EXPECT_FALSE(Indirect->MatchesForDynamicInstancing(*Indirect));
			World.ResetCachedMeshDrawCommands();
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, StaticSourcesSurviveGrowthHolesAndRepeatedPublication)
	{
		using namespace RendererPrivate;
		constexpr uint32 Count = 256;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, Count);
		EnqueueRenderCommand("StaticSourceLifetime", [&](FRHICommandListImmediate&) {
			const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			enum class ELayout { Direct, Shared, Unique, Mixed };
			for (auto Layout : {ELayout::Direct, ELayout::Shared, ELayout::Unique, ELayout::Mixed})
			{
				const auto& Owners = World.GetPrimitiveSceneInfos();
				World.ResetCachedMeshDrawCommands();
				const auto IsDirect = [&](uint32 Index) { return Layout == ELayout::Direct || (Layout == ELayout::Mixed && Index % 2); };
				const auto First = [&](uint32 Index) { return 3 * (Layout == ELayout::Unique ? Index : Index % 8); };
				const auto Select = [&](uint32 Index) {
					const auto& Owner = *Owners[Index];
					return World.SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
				};
				const auto Publish = [&](uint32 Index) {
					auto& Owner = *Owners[Index];
					FMeshDrawCommand Draw;
					Draw.bCached = Draw.bFinalized = true;
					Draw.DrawParameters = FRHIDrawArguments{3, IsDirect(Index) ? 2u : 1u, First(Index)};
					Draw.VertexStreams.push_back({0, nullptr, 0, 12});
					Draw.FragmentBindings.Parameters.push_back({.BindingIndex = 2, .Offset = 16});
					FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(EMeshPipelinePass::Forward));
					return FCachedCommandTestAccess::Store(Owner, Pipeline, std::move(Draw));
				};
				std::array<FCachedMeshDrawCommandInfo, Count> Locations;
				std::array<uintptr_t, Count> Addresses{};
				for (uint32 Round = 0; Round < 3; ++Round)
				{
					if (Round)
					{
						for (uint32 Index = 0; Index < Count; Index += 3)
							Owners[Index]->RemoveCachedMeshDrawCommands();
						for (uint32 Index = 0; Index < Count; ++Index)
							EXPECT_EQ(bool(Select(Index).Command), Index % 3 != 0);
					}
					const auto Step = Round ? 3u : 1u;
					for (uint32 Index = 0; Index < Count; Index += Step)
					{
						Locations[Index] = Publish(Index);
						ASSERT_TRUE(Locations[Index]);
						Addresses[Index] = reinterpret_cast<uintptr_t>(Select(Index).Command);
					}
					const auto Serial = World.GetCachedMeshDrawCommandRemovalSerial();
					for (uint32 Index = 0; Index < Count; ++Index)
					{
						const auto Selected = Select(Index);
						ASSERT_TRUE(Selected.Source && Selected.Command);
						EXPECT_EQ(Selected.Source, Locations[Index]);
						EXPECT_EQ(Selected.Source.MeshPass, EMeshPipelinePass::Forward);
						EXPECT_EQ(Selected.Source.StateBucketId == INDEX_NONE, IsDirect(Index));
						EXPECT_EQ(std::get<FRHIDrawArguments>(Selected.Command->DrawParameters).FirstVertex, First(Index));
						EXPECT_EQ(reinterpret_cast<uintptr_t>(Selected.Command), Addresses[Index]);
						if (Index >= 8)
							EXPECT_EQ(Selected.Command == Select(Index % 8).Command, !IsDirect(Index) && Layout != ELayout::Unique);
					}
					EXPECT_EQ(World.GetCachedMeshDrawCommandRemovalSerial(), Serial);
				}
			}
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, StaticPipelineOwnerFollowsStoredDrawThroughReplacementAndLastRelease)
	{
		using namespace RendererPrivate;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 2);
		FGraphicsMinimalPipelineStateId Direct;
		EnqueueRenderCommand("StaticPipelineOwnership", [&](FRHICommandListImmediate&) {
			auto& A = *World.GetPrimitiveSceneInfos()[0];
			auto& B = *World.GetPrimitiveSceneInfos()[1];
			auto Publish = [&](FPrimitiveSceneInfo& Owner, float Width, uint32 Instances, FGraphicsMinimalPipelineStateId& State) {
				FGraphicsMinimalPipelineStateInitializer Value{{.VertexDeclaration = new FTestMeshDeclaration}};
				Value.Rasterizer.LineWidth = Width;
				auto Pipeline = AcquirePersistentPipelineState(Value);
				State = Pipeline.GetId();
				FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(EMeshPipelinePass::Forward));
				FMeshDrawCommand Command;
				Command.bFinalized = Command.bCached = true;
				Command.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .InstanceCount = Instances};
				return FCachedCommandTestAccess::Store(Owner, std::move(Pipeline), std::move(Command));
			};
			// Each published source keeps the slot live, even when the bucket is shared.
			FGraphicsMinimalPipelineStateId Shared, Duplicate, Replacement;
			const auto First = Publish(A, 2.f, 1, Shared);
			ASSERT_TRUE(First);
			ASSERT_NE(First.StateBucketId, INDEX_NONE);
			const auto Second = Publish(B, 2.f, 1, Duplicate);
			ASSERT_TRUE(Second);
			EXPECT_EQ(First.StateBucketId, Second.StateBucketId);
			EXPECT_EQ(Shared, Duplicate);
			EXPECT_TRUE(Shared.Resolve());
			const auto Serial = World.GetCachedMeshDrawCommandRemovalSerial();
			const auto Again = Publish(A, 2.f, 1, Duplicate);
			EXPECT_EQ(Again.StateBucketId, Second.StateBucketId);
			EXPECT_GT(World.GetCachedMeshDrawCommandRemovalSerial(), Serial);
			EXPECT_TRUE(Shared.Resolve());

			const auto Multi = Publish(A, 3.f, 2, Direct);
			ASSERT_TRUE(Multi);
			EXPECT_EQ(Multi.StateBucketId, INDEX_NONE);
			EXPECT_TRUE(Direct.Resolve());
			EXPECT_TRUE(Shared.Resolve());
			B.RemoveCachedMeshDrawCommands();
			EXPECT_FALSE(Shared.Resolve());
			EXPECT_FALSE(Duplicate.Resolve());
			const auto Next = Publish(A, 4.f, 1, Replacement);
			ASSERT_TRUE(Next);
			EXPECT_NE(Next.StateBucketId, INDEX_NONE);
			EXPECT_FALSE(Direct.Resolve());
			EXPECT_TRUE(Replacement.Resolve());
			World.ResetCachedMeshDrawCommands();
			EXPECT_FALSE(Replacement.Resolve());
			ASSERT_TRUE(Publish(A, 5.f, 2, Direct));
		});
		FlushRenderingCommands();
		EXPECT_TRUE(Direct.Resolve());
		Scene.reset();
		FlushRenderingCommands();
		EXPECT_FALSE(Direct.Resolve());
	}

	TEST_F(FGPUSceneTests, StaticBucketsRespectPipelineSelectionAndSceneIdentity)
	{
		using namespace RendererPrivate;
		constexpr auto Pass = EMeshPipelinePass::Forward;
		auto& World = **Scene;
		AddStaticCommandTestPrimitives(World, 3);
		FSceneTestOwner OtherWorld;
		AddStaticCommandTestPrimitives(*OtherWorld, 1);
		EnqueueRenderCommand("StaticBucketSelection", [&](FRHICommandListImmediate&) {
			const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
			const auto Publish = [&](FPrimitiveSceneInfo& Owner, FXxHash64 Factory, FXxHash64 Layout) {
				FMeshDrawCommand Draw;
				Draw.bFinalized = Draw.bCached = true;
				Draw.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
				FCachedCommandTestAccess::Prepare(Owner, MeshPassMask(Pass));
				FCachedCommandTestAccess::Store(Owner, Pipeline, std::move(Draw), {.FactoryKey = Factory, .LayoutKey = Layout});
				return Owner.GetScene()->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, Pass);
			};
			const auto& Owners = World.GetPrimitiveSceneInfos();
			const auto A = Publish(*Owners[0], FXxHash64{1}, FXxHash64{1});
			const auto OtherLayout = Publish(*Owners[1], FXxHash64{1}, FXxHash64{2});
			const auto OtherFactory = Publish(*Owners[2], FXxHash64{2}, FXxHash64{1});
			ASSERT_TRUE(A.Command && OtherLayout.Command && OtherFactory.Command);
			for (const auto& Different : {OtherLayout, OtherFactory})
			{
				EXPECT_NE(A.Source.StateBucketId, Different.Source.StateBucketId);
				EXPECT_EQ(A.Command->GetDynamicInstancingHash(), Different.Command->GetDynamicInstancingHash());
				EXPECT_TRUE(A.Command->MatchesForDynamicInstancing(*Different.Command));
			}

			auto& Foreign = *OtherWorld->GetPrimitiveSceneInfos().front();
			const auto Other = Publish(Foreign, FXxHash64{1}, FXxHash64{1});
			ASSERT_TRUE(Other.Command);
			ASSERT_EQ(A.Source, Other.Source);
			EXPECT_NE(A.Command, Other.Command);
			EXPECT_FALSE(World.SelectStaticCommand(Foreign, *Foreign.GetStaticMeshes(), 0, Pass).Command);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, InstanceCullingViewsOwnIndependentGraphsAndSurviveCancellationAndAllocationFailure)
    {
        using namespace RendererPrivate;
        std::vector<FInstanceSceneData> Source;
        for (uint32 Index = 0; Index < 128; ++Index)
            Source.push_back({{Index + 1}, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}});
        Add(1, FInstanceSceneDataBuffers::TryCreate(Source).value()); Run();
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FMeshDrawCommandPassSet Resolved;
            auto Persistent = std::make_shared<FGPUSceneDynamicContext>((*Scene)->GPUScene);
            ASSERT_TRUE(Resolved.GPUSceneView.Bind(*Persistent, (*Scene)->GPUScene->GetPersistentRevision()));
            auto Binding = std::make_shared<FStaticMeshBatchBinding>();
            const auto Pipeline = AcquirePersistentPipelineState({{.VertexDeclaration = new FTestMeshDeclaration}});
            auto IndexBuffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("CullingIndices", 12, 4, EBufferUsageFlags::IndexBuffer));
            const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
            FMeshDrawCommand Command;
            Command.CachedPipelineId = Pipeline.GetId();
            Command.bCached = Command.bFinalized = true;
            Command.IndexBuffer = IndexBuffer;
            Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
            Command.FragmentBindings.Shader = Shader;
            FRDGBuilder SetupGraph;
            ASSERT_TRUE(Persistent->Upload(SetupGraph));
            FInstanceCullingResources CullingResources;
            FSceneView FirstView, SecondView;
            SecondView.ViewLocation = FVector3(1099511627776.0, 0.0, 0.0);
            constexpr auto Type = EMeshPipelinePass::GBuffer;
            auto MakeManager = [&](FRDGBuilder& Graph) -> FInstanceCullingManager& {
                auto& SceneUniforms = *Graph.AllocObject<FSceneUniformBuffer>();
                SceneUniforms.Set(*(*Scene)->GPUScene);
                return *Graph.AllocObject<FInstanceCullingManager>(Graph, SceneUniforms, CullingResources);
            };
            auto Register = [&](FMeshDrawCommandPassSet& Draws, FRDGBuilder& Graph, FInstanceCullingManager& Manager, const FSceneView& View,
                FInstanceCullingTelemetry& Stats, uint32 Count, bool Async, bool Observe = false) {
                Draws.GPUSceneView = Resolved.GPUSceneView;
                auto& Pass = Draws.Get(Type);
                Pass.ReservePassInputs(Count);
                for (uint32 Index = 0; Index < Count; ++Index)
                    Pass.AddCachedMeshDrawCommand(Command, std::array{Index < 64 ? 0.f : 1.f, 0.f, 0.f},
                        Pass.AddInstance({.SceneData = {Index % 128}, .Metadata = {.bSupportsGBuffer = true,
                            .bSupportsDynamicInstancing = true, .Culling = EMeshInstanceCulling::Optional}}), 0);
                auto Context = Manager.CreateContext(Manager.RegisterView(View), Type, true, Observe);
                EXPECT_TRUE(SetupMeshDrawCommands(Graph, Draws, *Persistent, true, 128, std::move(Context)));
                EXPECT_TRUE(Manager.RegisterPass(Pass, Stats, Async));
                return &Pass.GetInstanceCullingContext();
            };
            auto Build = [&](FRDGBuilder& Graph, const FSceneView& View, FInstanceCullingTelemetry& Stats,
                FInstanceCullingDrawParams& Output, bool Async, bool Observe = false) {
                FSceneUniformBuffer Uniforms;
                Uniforms.Set(*(*Scene)->GPUScene);
                FInstanceCullingManager Manager(Graph, Uniforms, CullingResources);
                FMeshDrawCommandPassSet Draws;
                const auto SubmissionReferences = Persistent.use_count();
                EXPECT_TRUE(Manager.SceneUniforms.GetBuffer(Graph)->GPUSceneInstanceSceneData);
                const auto InstanceBuffer = Persistent->GetGPUScene().GetResourceBuffers()[1];
                const auto References = InstanceBuffer->GetRefCount();
                auto Context = Register(Draws, Graph, Manager, View, Stats, 128, Async, Observe);
                EXPECT_TRUE(Manager.SealPhase(Type));
                EXPECT_TRUE(Draws.Get(Type).BuildRenderingCommands(Graph, Output));
                EXPECT_EQ(InstanceBuffer->GetRefCount(), References);
                EXPECT_EQ(Persistent.use_count(), SubmissionReferences);
                EXPECT_EQ(Context->GetCandidateCount(), 128u);
                EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems().size(), 2u);
                if (Context->GetGenericLoadBalancer().GetItems().size() == 2)
                {
                    EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[0].GetInstanceDataOffset(), 0u);
                    EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[1].GetInstanceDataOffset(), 64u);
                    EXPECT_EQ(Context->GetGenericLoadBalancer().GetItems()[1].GetBatchPrefix(), 0u);
                }
                // Retire the entire pass, manager and scene wrapper before compile or execution.
                EXPECT_EQ(Context->ObservesVisibility(), Observe);
                return &Context->GetGraphResult();
            };
            {
                FInstanceCullingTelemetry Stats;
                FRDGBuilder Graph;
                Graph.BeginCapture();
                auto& Manager = MakeManager(Graph);
                FInstanceCullingDrawParams Empty;
                FMeshDrawCommandPassSet Draws;
                Register(Draws, Graph, Manager, FirstView, Stats, 0, false);
                ASSERT_TRUE(Manager.SealPhase(Type));
                ASSERT_TRUE(Draws.Get(Type).BuildRenderingCommands(Graph, Empty));
                ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
                EXPECT_EQ(Stats.GPUCullingNoEligibleGroupViews, 1u);
                EXPECT_FALSE(Empty.DrawIndirectArgsBuffer.GetBuffer());
                EXPECT_FALSE(Empty.InstanceIds[Empty.Visible].operator->());
                EXPECT_FALSE(Empty.InstanceIds[Empty.Direct].operator->());
                EXPECT_TRUE(Graph.GetPasses().empty());
            }
            // Hold the simulated GPU completion until both the mesh pass and RDG storage have retired.
            {
                std::shared_ptr<const FGPUCullingVisibilityQuery> Query;
                std::weak_ptr<int> GraphLifetime;
                std::weak_ptr<const FPipelineLayoutDesc> PassLifetime;
                FByteBuffer Payload;
                FInstanceCullingTelemetry Stats;
                {
                    FRDGBuilder Graph;
                    Graph.Configure({.bEnablePassCulling = true});
                    GraphLifetime = *Graph.AllocObject<std::shared_ptr<int>>(std::make_shared<int>());
                    auto& Manager = MakeManager(Graph);
                    FInstanceCullingDrawParams Output;
                    {
                        FMeshDrawCommandPassSet Draws;
                        auto& Pass = Draws.Get(Type);
                        auto Layout = std::make_shared<const FPipelineLayoutDesc>();
                        PassLifetime = Layout;
                        (void)Pass.GetPipelineStateId({{.VertexDeclaration = new FTestMeshDeclaration, .PipelineLayout = std::move(Layout)}});
                        auto* Context = Register(Draws, Graph, Manager, FirstView, Stats, 128, false, true);
                        ASSERT_TRUE(Manager.SealPhase(Type));
                        ASSERT_TRUE(Pass.BuildRenderingCommands(Graph, Output));
                        const auto& Result = Context->GetGraphResult();
                        auto Actual = Result.Arguments;
                        ASSERT_EQ(Actual.size(), 2u);
                        Actual[1].InstanceCount = 64;
                        const auto Bytes = std::as_bytes(std::span(Actual));
                        Payload.assign(Bytes.begin(), Bytes.end());
                        // The test RHI supplies the producer's bytes instead of running a compute shader.
                        auto Buffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("PendingArgs",
                            static_cast<uint32>(Bytes.size()), 4, EBufferUsageFlags::SourceCopy));
                        auto& Commands = Executor.GetImmediateCommandList();
                        Commands.SwitchPipeline(ERHIPipeline::Graphics);
                        Commands.Transition({Buffer.GetReference(), ERHIAccess::None, ERHIAccess::TransferRead});
                        auto Handle = Graph.RegisterExternalBuffer(Buffer, "PendingArgs", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
                        const auto Producer = RDGTest::AddPass(Graph, "DrawProducer", ERDGPassType::Copy,
                            RDGTest::FEmpty{}, [](FRHICommandListImmediate&) {});
                        FMeshDrawCommandStatsManager Observer({.bGPUVisibility = true});
                        Query = Observer.QueueDrawRDGIndirectArgsReadback(Graph, Type, {Handle, 0, Bytes.size()}, Producer,
                            [&Result] { return FGPUCullingVisibilityQuery::FInput{Result.CandidateCount, Result.Arguments}; });
                        ASSERT_FALSE(PassLifetime.expired());
                    }
                    EXPECT_TRUE(PassLifetime.expired());
                    Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
                    Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
                }
                FRDGBuilder::WaitForAsyncDeleteTask();
                EXPECT_TRUE(GraphLifetime.expired());
                ASSERT_TRUE(Query);
                EXPECT_EQ(Query->GetState(), ERHIGPUReadbackState::Pending);
                ASSERT_TRUE(Backend.PendingReadback);
                Backend.PendingReadback->Complete(std::move(Payload));
                Backend.PendingReadback.reset();
                const auto Counts = Query->GetCounts();
                ASSERT_TRUE(Counts);
                EXPECT_EQ(Counts->Candidates, 128u);
                EXPECT_EQ(Counts->Visible, 64u);
                EXPECT_EQ(Counts->Culled, 64u);
            }
            // Two contexts exceed the 16-bit local candidate ceiling in aggregate.
            // A third crosses X. Only exhausted dispatch or storage capacity should split it.
            enum class ELimit { XOnly, Dispatch, Storage };
            for (const auto Limit : {ELimit::XOnly, ELimit::Dispatch, ELimit::Storage})
            {
                constexpr uint32 Count = 32769;
                const bool Merged = Limit == ELimit::XOnly;
                RHI.SetCullingLimits(1026, Limit == ELimit::Storage ? 2 * Count * sizeof(uint32) : 128u << 20,
                    true, Limit == ELimit::Dispatch ? 8 : 65535);
                FInstanceCullingTelemetry Stats;
                FRDGBuilder Graph;
                Graph.BeginCapture();
                auto& Manager = MakeManager(Graph);
                FInstanceCullingDrawParams A, Empty, B, C;
                std::array<FMeshDrawCommandPassSet, 4> Draws;
                Register(Draws[0], Graph, Manager, FirstView, Stats, Count, false);
                Register(Draws[1], Graph, Manager, FirstView, Stats, 0, false);
                Register(Draws[2], Graph, Manager, SecondView, Stats, Count, false);
                Register(Draws[3], Graph, Manager, FirstView, Stats, 1, false);
                ASSERT_TRUE(Manager.SealPhase(Type));
                ASSERT_TRUE(Draws[0].Get(Type).BuildRenderingCommands(Graph, A));
                ASSERT_TRUE(Draws[1].Get(Type).BuildRenderingCommands(Graph, Empty));
                ASSERT_TRUE(Draws[2].Get(Type).BuildRenderingCommands(Graph, B));
                ASSERT_TRUE(Draws[3].Get(Type).BuildRenderingCommands(Graph, C));
                ASSERT_FALSE(B.DrawIndirectArgsBuffer.IsResolved());
                ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
                EXPECT_EQ(Stats.GPUCullingCandidates, 2 * Count + 1);
                EXPECT_EQ(Stats.GPUCullingNoEligibleGroupViews, 1u);
                EXPECT_EQ(A.DrawIndirectArgsBuffer.GetBuffer(), B.DrawIndirectArgsBuffer.GetBuffer());
                EXPECT_EQ(A.DrawIndirectArgsBuffer.GetBuffer() == C.DrawIndirectArgsBuffer.GetBuffer(), Merged);
                EXPECT_EQ(B.DrawIndirectArgsBuffer.GetRange().Offset, 2 * sizeof(FRHIDrawIndexedIndirectArguments));
                EXPECT_EQ(C.DrawIndirectArgsBuffer.GetRange().Offset, Merged ? 4 * sizeof(FRHIDrawIndexedIndirectArguments) : 0u);
                const auto* Ids = B.InstanceIds[B.Visible]->GPUSceneInstanceIds;
                EXPECT_EQ(Ids->GetRange().Offset, Count * sizeof(uint32));
                EXPECT_EQ(Ids->GetRange().Size, Count * sizeof(uint32));
                EXPECT_EQ(Ids->GetBuffer()->GetDesc().Size, (2 * Count + Merged) * sizeof(uint32));
            }
            RHI.SetCullingLimits(65535, 128u << 20);
            // Mixing queue policies must split otherwise compatible work.
            {
                FInstanceCullingTelemetry Stats;
                FRDGBuilder Graph;
                Graph.BeginCapture();
                auto& Manager = MakeManager(Graph);
                FMeshDrawCommandPassSet First, Second;
                Register(First, Graph, Manager, FirstView, Stats, 128, false);
                Register(Second, Graph, Manager, SecondView, Stats, 128, true);
                ASSERT_TRUE(Manager.SealPhase(Type));
                FInstanceCullingDrawParams A, B;
                ASSERT_TRUE(First.Get(Type).BuildRenderingCommands(Graph, A));
                ASSERT_TRUE(Second.Get(Type).BuildRenderingCommands(Graph, B));
                ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
                EXPECT_NE(A.DrawIndirectArgsBuffer.GetBuffer(), B.DrawIndirectArgsBuffer.GetBuffer());
                EXPECT_EQ(A.DrawIndirectArgsBuffer.GetRange().Offset, 0u);
                EXPECT_EQ(B.DrawIndirectArgsBuffer.GetRange().Offset, 0u);
                EXPECT_EQ(Stats.GPUCullingAsyncComputeEligibleViews, 1u);
            }
            FRDGBuilder Rejected; Rejected.Configure({.bEnableAsyncCompute = true});
            Rejected.BeginCapture();
            FInstanceCullingTelemetry FirstTelemetry, SecondTelemetry;
            FInstanceCullingDrawParams Params;
            auto Second = Build(Rejected, SecondView, SecondTelemetry, Params, true, true);
            // Abandon a pending merge with and without visibility observation.
            for (const bool Observe : {false, true})
            {
                FirstTelemetry = {};
                FRDGBuilder Abandoned;
                FInstanceCullingDrawParams Output;
                auto First = Build(Abandoned, FirstView, FirstTelemetry, Output, true, Observe);
                EXPECT_FALSE(First->bDispatched);
            }
            EXPECT_FALSE(Second->bDispatched);
            EXPECT_EQ(FirstTelemetry.GPUCullingBufferBytes, 128u * sizeof(uint32) + 2u * (sizeof(FInstanceCullingLoadBalancer::FPackedItem) + 8u + sizeof(FRHIDrawIndexedIndirectArguments)));
            EXPECT_GT(FirstTelemetry.GPUCullingSceneCapacityBytes, 0u);
            EXPECT_EQ(FirstTelemetry.GPUCullingStandaloneSceneCapacityBytes, 0u);
            RHI.EnableIndependentComputeForCompilation();
            {
                auto Reads = Rejected.AllocParameters<FInstanceCullingDrawParams>();
                Reads->InstanceIds = Params.InstanceIds;
                Reads->DrawIndirectArgsBuffer = Params.DrawIndirectArgsBuffer;
                Rejected.AddPass("Culling.Consumer", ERDGPassType::Graphics, Reads,
                    [](FRHICommandListImmediate&, const FInstanceCullingDrawParams&) {});
                ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Rejected));
                EXPECT_TRUE(Rejected.HasCompiledPlan());
                EXPECT_FALSE(Rejected.GetGPUCompletion()); EXPECT_FALSE(Second->bDispatched);
                EXPECT_TRUE(std::ranges::any_of(Rejected.GetExecutionPlan().Batches, [](const auto& Batch) { return Batch.Queue == ERDGQueueAssignment::AsyncCompute; }));
                const auto Capture = Rejected.Capture();
                EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [](const auto& Use) {
                    return Use.ShaderBindingName == "InstanceSceneData" && Use.Access == ERHIAccess::ComputeShaderRead;
                }), 1);
                const auto Passes = Rejected.GetPasses();
                const auto Consumer = std::ranges::find(Passes, "Culling.Consumer", &FRDGCompiledPass::Name);
                ASSERT_NE(Consumer, Passes.end());
                const auto ConsumerIndex = static_cast<uint32>(Consumer - Passes.begin());
                EXPECT_TRUE(std::ranges::any_of(Rejected.Capture().Dependencies, [&](const auto& Dependency) { return Dependency.AfterPass == ConsumerIndex; }));
                EXPECT_FALSE(Rejected.GetExecutionPlan().Dependencies.empty());
            }
            {
                FInstanceCullingTelemetry Telemetry;
                FRDGBuilder Graph;
                FInstanceCullingDrawParams Output;
                auto CompileRejected = Build(Graph, FirstView, Telemetry, Output, false);
                FRDGBudget Budget; Budget.MaxPasses = 0; Graph.Configure({.Budget = Budget});
                EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
                EXPECT_FALSE(Graph.GetGPUCompletion()); EXPECT_FALSE(CompileRejected->bDispatched);
            }
            FInstanceCullingTelemetry RetryTelemetry;
            {
                FRDGBuilder Graph;
                FInstanceCullingDrawParams Output;
                auto Retry = Build(Graph, FirstView, RetryTelemetry, Output, false);
                // Physical allocation failure is fatal. Keep the normal retry in the parent process.
                EXPECT_DEATH({
                    RHI.bFailIndirectAllocation = true;
                    Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
                }, "RDG allocation failed for resource");
                Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);

                Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
                EXPECT_TRUE(Graph.GetGPUCompletion());
                EXPECT_FALSE(Retry->bDispatched);
                EXPECT_EQ(RetryTelemetry.GPUCullingDispatchFailureViews, 1u);
                EXPECT_EQ(Retry->Arguments.size(), 2u);
            }
        });
        FlushRenderingCommands();
        EXPECT_EQ(Run().UploadBytes, 0u);
    }

	TEST_F(FGPUSceneTests, ReorderIsFreeAndSingleInstancePayloadIsOnePatch)
	{
		auto* Proxy = Add(1, Sources({10, 20, 30})); Run();
		const auto Offset = Info().InstanceSceneDataOffset;
		Proxy->Source = Sources({30, 10, 20});
		Dirty(EGPUSceneDirtyState::InstanceData);
		EXPECT_EQ(Run().UploadBytes, 0u);
		FPrimitiveCustomData Changed;
		Changed.Values[11] = 42.f;
		Proxy->Source = Sources({30, 10, 20}, Changed);
		Dirty(EGPUSceneDirtyState::InstanceData);
		const auto Result = Run();
		EXPECT_EQ(Result.UploadBytes, sizeof(FPrimitiveCustomData));
		EXPECT_EQ(Result.UploadRanges, 1u);
		EXPECT_EQ(Info().InstanceSceneDataOffset, Offset);
		EXPECT_EQ((*Scene)->GPUScene->GetInstancePayloadData()[Offset + 1].Values[11], 42.f);
		EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, FullInstanceInputsRejectInvalidRowsAndOwnTheirStorage)
	{
		std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 7}, {.Id = 7}}};
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].Id = 0;
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].Id = 3;
		Rows[1].LocalToPrimitive = FMatrix(0.0);
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].LocalToPrimitive = FMatrix(1.0);
		Rows[1].LocalToPrimitive[3][0] = std::numeric_limits<double>::infinity();
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].LocalToPrimitive = FMatrix(1.0);
		Rows[1].CustomData.Values[2] = 42.f;
		auto Packet = FStaticMeshRenderInstances::TryCreate(Rows);
		ASSERT_TRUE(Packet);
		Rows[1] = Rows[0];
		FInstancedStaticMeshSceneProxy Proxy(nullptr, {}, std::move(*Packet));
		const auto* Source = Proxy.GetInstanceSceneDataBuffers();
		ASSERT_EQ(Source->GetInstances().size(), 2u);
		EXPECT_EQ(Source->GetInstances().front().Id.Id, 7u);
		EXPECT_EQ(Source->GetByRelativeId(0).Id.Id, 3u);
		EXPECT_EQ(Source->GetByRelativeId(0).CustomData.Values[2], 42.f);

		std::array<FInstanceSceneData, 2> Independent{{{.Id = {2}}, {.Id = {2}}}};
		EXPECT_FALSE(FInstanceSceneDataBuffers::TryCreate(Independent));
		Independent[0].Id = {};
		EXPECT_FALSE(FInstanceSceneDataBuffers::TryCreate(Independent));
		Independent[0].Id = {1};
		Independent[0].CustomData.Values[0] = std::numeric_limits<float>::infinity();
		EXPECT_FALSE(FInstanceSceneDataBuffers::TryCreate(Independent));
	}

	TEST_F(FGPUSceneTests, InstancedProxyUpdatesPreserveTypedAndEmptySnapshots)
	{
		auto RenderData = std::make_unique<FStaticMeshRenderData>();
		RenderData->LocalBounds = FBox(FVector3(-1.0), FVector3(1.0));
		FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, FPrimitiveComponentId{1},
			std::make_unique<FStaticMeshSceneProxy>(RenderData.get(), std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0));
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 1u);
		std::vector<FStaticMeshRenderInstance> Instances;
		Instances.push_back({20, Math::TranslationMatrix(FVector3(2.0, 0.0, 0.0)), {}});
		Instances.push_back({10, FMatrix(1.0), {}});
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances::TryCreate(Instances).value());
		EXPECT_EQ(Run().UploadBytes, 0u);
		EXPECT_EQ(Info().NumInstanceSceneDataEntries, 1u);

		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(**Scene, FPrimitiveComponentId{1},
			std::make_unique<FInstancedStaticMeshSceneProxy>(RenderData.get(), std::vector<FMaterialRenderProxy*>{}, FStaticMeshRenderInstances{}), FMatrix(1.0));
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 0u);
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances::TryCreate(Instances).value());
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 2u);
		const auto Offset = Info().InstanceSceneDataOffset;
		EXPECT_EQ(Info().GetLocalBounds().Max.x, 3.0);
		const auto Parent = Math::TranslationMatrix(FVector3(10.0, 0.0, 0.0)) * Math::ScaleMatrix(FVector3(-2.0, 1.0, 1.0));
		(*Scene)->UpdatePrimitiveTransform(FPrimitiveComponentId{1}, Parent);
		Run();
		// GPU rows are in stable ID order, even when the authored rows are reversed.
		const auto Packed = (*Scene)->GPUScene->GetInstanceSceneData();
		EXPECT_FLOAT_EQ(Packed[Offset].Data[12].x, 10.f);
		EXPECT_FLOAT_EQ(Packed[Offset + 1].Data[12].x, 6.f);
		EXPECT_FLOAT_EQ(Packed[Offset + 1].Data[4].x, -0.5f);
		EXPECT_FLOAT_EQ(Packed[Offset + 1].Data[15].w, -1.f);
		std::ranges::reverse(Instances);
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances::TryCreate(Instances).value());
		EXPECT_EQ(Run().UploadBytes, 0u);
		EXPECT_EQ(Info().InstanceSceneDataOffset, Offset);
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances{});
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 0u);
		EXPECT_FALSE(Info().GetLocalBounds().bIsValid);
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances::TryCreate(Instances).value());
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 2u);
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, {});
		Run(); EXPECT_EQ(Info().NumInstanceSceneDataEntries, 0u);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1});
		(*Scene)->UpdatePrimitiveInstances(FPrimitiveComponentId{1}, FStaticMeshRenderInstances::TryCreate(Instances).value());
		Run();
		EXPECT_TRUE((*Scene)->GetPrimitiveSceneInfos().empty());
	}

	TEST_F(FGPUSceneTests, FragmentedUpdatesShareUnchangedPagesWithoutRetainingOldSnapshots)
	{
		const FPrimitiveComponentId Id{1};
		const FMatrix Identity(1.0);
		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		const auto Hole = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		std::vector<FStaticMeshRenderInstance> Rows(1024);
		for (uint32 I = 0; I < Rows.size(); ++I)
			Rows[I] = {I + 1, I % 2 ? Mirror : Identity};
		FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, Id,
			std::make_unique<FInstancedStaticMeshSceneProxy>(nullptr, std::vector<FMaterialRenderProxy*>{},
				FStaticMeshRenderInstances::TryCreate(Rows).value()), Identity);
		Run();
		auto Patch = [&](uint32 First, uint32 End, const FMatrix& Matrix) {
			FInstanceDataDelta Changes;
			for (uint32 I = First; I < End; ++I)
			{
				Rows[I].LocalToPrimitive = Matrix;
				Changes.Transforms.push_back({{I + 1}, Matrix});
			}
			(*Scene)->UpdatePrimitiveInstances(Id, std::move(Changes));
			Run();
		};
		// Compare the paged output with a scalar traversal, including exact run boundaries.
		auto Verify = [&] {
			ASSERT_TRUE(Info().InstanceGroups);
			for (uint32 Sign = 0; Sign < 2; ++Sign)
			{
				const auto& Group = (*Info().InstanceGroups)[Sign];
				const auto& Matrix = Sign ? Mirror : Identity;
				uint32 Cursor = 0, Count = 0;
				Group.ForEachRun([&](const FMeshInstanceRun& Run) {
					while (Cursor < Rows.size() && Rows[Cursor].LocalToPrimitive != Matrix) ++Cursor;
					const uint32 Start = Cursor;
					while (Cursor < Rows.size() && Rows[Cursor].LocalToPrimitive == Matrix) ++Cursor;
					EXPECT_EQ(Run.FirstRelativeInstance, Start);
					EXPECT_EQ(Run.GetNumInstances(), Cursor - Start);
					Count += Cursor - Start;
				});
				for (; Cursor < Rows.size(); ++Cursor) EXPECT_NE(Rows[Cursor].LocalToPrimitive, Matrix);
				EXPECT_EQ(Count, Group.NumInstances);
			}
		};
		std::weak_ptr<const FMeshInstanceGroups> Previous = Info().InstanceGroups;
		{
			const auto Snapshot = Info().InstanceGroups;
			ASSERT_TRUE(Snapshot);
			ASSERT_GT(Snapshot->GetPages().size(), 2u);
			Patch(1, 2, Identity);
			Verify();
			const auto& Current = (*Info().InstanceGroups)[0];
			EXPECT_NE(Current.GetPageRuns(0).data(), (*Snapshot)[0].GetPageRuns(0).data());
			EXPECT_EQ(Current.GetPageRuns(1).data(), (*Snapshot)[0].GetPageRuns(1).data());
			EXPECT_EQ((*Snapshot)[0].GetPageRuns(0).front().GetNumInstances(), 1u);
			EXPECT_EQ(Current.GetPageRuns(0).front().GetNumInstances(), 3u);
		}
		EXPECT_TRUE(Previous.expired());
		Patch(127, 513, Mirror);
		Verify();
		Patch(384, 385, Hole);
		Verify();
		Patch(384, 385, Mirror);
		Verify();
		Patch(127, 128, Identity);
		Verify();
		Patch(0, 900, Identity);
		Verify();
		EXPECT_EQ(Info().InstanceGroups->GetPages().size(), 1u);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, Id);
		Run();
	}

	TEST_F(FGPUSceneTests, TransformDeltasJoinRunsAcrossBlocksAndKeepOldSlicesAlive)
	{
		const FPrimitiveComponentId Id{2};
		const FMatrix Identity(1.0);
		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		const auto Inactive = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		std::vector<FStaticMeshRenderInstance> Rows(193);
		for (uint32 I = 0; I < Rows.size(); ++I) Rows[I].Id = 193 - I;
		Add(1); // Relative blocks start at a nonzero physical offset.
		FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, Id,
			std::make_unique<FInstancedStaticMeshSceneProxy>(nullptr, std::vector<FMaterialRenderProxy*>{},
				FStaticMeshRenderInstances::TryCreate(Rows).value()), Identity);
		Run();
		auto& Primitive = Info(1);
		EXPECT_EQ(Primitive.DenseInstanceWinding, 1);
		auto Patch = [&](std::initializer_list<FInstanceTransformUpdate> Changes) {
			(*Scene)->UpdatePrimitiveInstances(Id, FInstanceDataDelta{.Transforms = Changes});
			Run();
			return Primitive.InstanceGroups;
		};
		// The first run spans three complete blocks, including bit 63 of each.
		const auto Tail = Patch({{{193}, Mirror}});
		ASSERT_TRUE(Tail);
		ASSERT_EQ((*Tail)[0].GetPageRuns(0).size(), 1u);
		EXPECT_EQ((*Tail)[0].GetPageRuns(0).front().GetNumInstances(), 192u);
		EXPECT_EQ((*Tail)[1].NumInstances, 1u);
		const auto Split = Patch({{{64}, Mirror}, {{65}, Mirror}, {{128}, Inactive}});
		ASSERT_TRUE(Split);
		ASSERT_EQ((*Split)[0].GetPageRuns(0).size(), 3u);
		ASSERT_EQ((*Split)[1].GetPageRuns(0).size(), 2u);
		EXPECT_EQ((*Split)[1].GetPageRuns(0)[0].FirstRelativeInstance, 63u);
		EXPECT_EQ((*Split)[1].GetPageRuns(0)[0].GetNumInstances(), 2u);
		EXPECT_EQ((*Split)[0].GetPageRuns(0)[1].GetNumInstances(), 62u);
		EXPECT_EQ((*Split)[0].GetPageRuns(0)[2].FirstRelativeInstance, 128u);
		EXPECT_EQ((*Split)[0].GetPageRuns(0)[2].GetNumInstances(), 64u);
		EXPECT_TRUE(Primitive.bHasInactiveInstances);
		const auto Joined = Patch({{{64}, Identity}, {{65}, Identity}, {{128}, Identity}});
		ASSERT_TRUE(Joined);
		EXPECT_EQ((*Joined)[0].GetPageRuns(0).front().GetNumInstances(), 192u);
		EXPECT_FALSE(Primitive.bHasInactiveInstances);
		EXPECT_FALSE(Patch({{{193}, Identity}}));
		EXPECT_EQ(Primitive.DenseInstanceWinding, 1);
		EXPECT_EQ((*Split)[1].GetPageRuns(0)[0].GetNumInstances(), 2u);
		EXPECT_EQ((*Tail)[0].GetPageRuns(0).front().GetNumInstances(), 192u);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, Id);
		Run();
	}

	TEST_F(FGPUSceneTests, TransformDeltasPreserveOrderBoundsAndSparseSelection)
	{
		FStaticMeshRenderData Mesh;
		Mesh.LocalBounds = FBox(FVector3(-1.0), FVector3(1.0));
		const FPrimitiveComponentId Id{1};
		const auto Translation = [](double X) { return Math::TranslationMatrix(FVector3(X, 0.0, 0.0)); };
		const auto Mirror = Math::ScaleMatrix(FVector3(-1.0, 1.0, 1.0));
		std::vector<FStaticMeshRenderInstance> Rows(130);
		for (uint32 I = 0; I < Rows.size(); ++I) Rows[I].Id = 130 - I;
		Rows.front().LocalToPrimitive = Translation(20.0) * Mirror;
		Rows.back().LocalToPrimitive = Translation(10.0);
		FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, Id,
			std::make_unique<FInstancedStaticMeshSceneProxy>(&Mesh, std::vector<FMaterialRenderProxy*>{},
				FStaticMeshRenderInstances::TryCreate(Rows).value()), FMatrix(1.0));
		auto Packs = [&] {
			uint64 Count = 0;
			EnqueueRenderCommand("ReadInstancePacks", [&](FRHICommandListImmediate&) {
				Count = (*Scene)->GPUScene->GetStatistics().CPUInstanceTransformPacks;
			});
			FlushRenderingCommands();
			return Count;
		};
		auto Move = [&](uint32 Key, const FMatrix& Matrix) {
			(*Scene)->UpdatePrimitiveInstances(Id, FInstanceDataDelta{.Transforms = {{{Key}, Matrix}}});
		};
		Run();
		const auto Before = Packs();
		const auto Offset = Info().InstanceSceneDataOffset;
		const auto Groups = Info().InstanceGroups;
		ASSERT_TRUE(Groups);
		EXPECT_EQ(Info().GetLocalBounds().Max.x, 21.0);
		Move(999, Translation(5.0));
		Move(1, FMatrix(0.0));
		Move(130, Rows.front().LocalToPrimitive);
		EXPECT_EQ(Run().UploadBytes, 0u);
		EXPECT_EQ(Packs(), Before);

		FPrimitiveCustomData Tint;
		Tint.Values[5] = 2.f;
		(*Scene)->UpdatePrimitiveInstances(Id, FInstanceDataDelta{
			.Transforms = {{{130}, Translation(4.0) * Mirror}}, .CustomData = {{{1}, Tint}}});
		EXPECT_EQ(Run().UploadBytes, sizeof(FPrimitiveSceneShaderData) + sizeof(FInstanceSceneShaderData) + sizeof(Tint));
		EXPECT_EQ(Packs(), Before + 1);
		EXPECT_EQ(Info().GetLocalBounds().Max.x, 11.0);
		EXPECT_EQ(Info().InstanceGroups, Groups);
		EXPECT_EQ((*Scene)->GPUScene->GetInstancePayloadData()[Offset], Tint);
		EXPECT_FLOAT_EQ((*Scene)->GPUScene->GetInstanceSceneData()[Offset + 129].Data[12].x, 4.f);

		Move(1, Translation(-8.0));
		Move(130, Translation(5.0));
		Run();
		EXPECT_EQ(Packs(), Before + 3);
		EXPECT_EQ(Info().DenseInstanceWinding, 1);
		EXPECT_FALSE(Info().InstanceGroups);
		EXPECT_EQ(Info().GetLocalBounds().Min.x, -9.0);
		EXPECT_EQ(Info().GetLocalBounds().Max.x, 6.0);
		EXPECT_EQ((*Groups)[1].GetPageRuns(0).front().FirstRelativeInstance, 129u);
		Move(1, Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20)));
		Run();
		EXPECT_TRUE(Info().bHasInactiveInstances);
		ASSERT_TRUE(Info().InstanceGroups);
		EXPECT_EQ((*Info().InstanceGroups)[0].GetPageRuns(0).front().FirstRelativeInstance, 1u);
		Move(1, Mirror);
		Run();
		EXPECT_FALSE(Info().bHasInactiveInstances);
		EXPECT_EQ(Packs(), Before + 5);

		Move(130, Translation(99.0));
		Rows.resize(1);
		Rows.front().Id = 10;
		(*Scene)->UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
		Move(10, Translation(7.0));
		Run();
		EXPECT_EQ(Packs(), Before + 6);
		EXPECT_EQ(Info().NumInstanceSceneDataEntries, 1u);
		EXPECT_EQ(Info().GetLocalBounds().Max.x, 8.0);
		Move(10, Translation(20.0));
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, Id);
		Run();
		EXPECT_EQ(Packs(), Before + 6);
	}

	TEST_F(FGPUSceneTests, CustomRowsFollowStableIdsAcrossReplacementAndSceneReuse)
	{
		FStaticMeshRenderData Mesh;
		Mesh.LocalBounds = FBox(FVector3(-1.0), FVector3(1.0));
		const FPrimitiveComponentId Id{1};
		std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 90}, {.Id = 3}}};
		auto AddProxy = [&] {
			FSceneInterfaceTestAccess::AddPrimitiveProxy(**Scene, Id,
				std::make_unique<FInstancedStaticMeshSceneProxy>(&Mesh, std::vector<FMaterialRenderProxy*>{},
					FStaticMeshRenderInstances::TryCreate(Rows).value()), FMatrix(1.0));
		};
		auto Edit = [&](uint32 Key, float Value) {
			FInstanceCustomDataUpdate Update{{Key}};
			Update.Data.Values[5] = Value;
			(*Scene)->UpdatePrimitiveInstances(Id, FInstanceDataDelta{.CustomData = {Update}});
		};
		auto Read = [&](uint32 Relative) {
			return (*Scene)->GPUScene->GetInstancePayloadData()[Info().InstanceSceneDataOffset + Relative].Values[5];
		};
		AddProxy();
		Edit(90, 1.f);
		Run();
		EXPECT_EQ(Read(1), 1.f);
		const auto Offset = Info().InstanceSceneDataOffset;
		Edit(90, 1.f);
		Edit(77, 7.f);
		Edit(3, std::numeric_limits<float>::infinity());
		EXPECT_EQ(Run().UploadBytes, 0u);
		Edit(90, 2.f);
		Edit(90, 3.f);
		const auto Result = Run();
		EXPECT_EQ(Result.UploadBytes, sizeof(FPrimitiveCustomData));
		EXPECT_EQ(Result.UploadRanges, 1u);
		EXPECT_EQ(Info().InstanceSceneDataOffset, Offset);
		EXPECT_EQ(Read(0), 0.f);
		EXPECT_EQ(Read(1), 3.f);
		EXPECT_EQ(Run().UploadBytes, 0u);

		Edit(90, 4.f);
		Rows[1].Id = 120;
		(*Scene)->UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
		Edit(120, 5.f);
		Run();
		EXPECT_EQ(Read(0), 0.f);
		EXPECT_EQ(Read(1), 5.f);
		Edit(120, 6.f);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, Id);
		Edit(120, 7.f);
		AddProxy();
		Run();
		EXPECT_EQ(Read(1), 0.f);

		Edit(90, 8.f);
		EnqueueRenderCommand("RejectInstanceUpload", [&](FRHICommandListImmediate&) {
			(*Scene)->UpdateAllPrimitiveSceneInfos();
			FRDGBuilder Graph;
			auto Pending = (*Scene)->GPUScene->Update(Graph);
			EXPECT_EQ(Pending.UploadBytes, sizeof(FPrimitiveCustomData));
			FRDGBudget Budget;
			Budget.MaxPasses = 0;
			Graph.Configure({.Budget = Budget});
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
			EXPECT_FALSE((*Scene)->GPUScene->CompleteUpdate(Graph, Pending));
		});
		FlushRenderingCommands();
		Edit(120, 9.f);
		EXPECT_EQ(Run().UploadBytes, 2 * sizeof(FPrimitiveCustomData));
		EXPECT_EQ(Read(0), 8.f);
		EXPECT_EQ(Read(1), 9.f);
		EXPECT_EQ(Run().UploadBytes, 0u);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, Id);
		Run();
	}

	TEST_F(FGPUSceneTests, SceneUpdateCoalescesTransformsAndSkipsUnpublishedPrimitives)
	{
		auto& World = **Scene;
		const FPrimitiveComponentId Id{1};
		const auto AddProxy = [&] {
			FSceneInterfaceTestAccess::AddPrimitiveProxy(World, Id, std::make_unique<FSnapshotProxy>(), FMatrix(1.0));
		};
		const auto CheckVisits = [&](uint64 Expected) {
			EnqueueRenderCommand("CheckUpdateVisits", [&, Expected](FRHICommandListImmediate&) {
				EXPECT_EQ(World.GPUScene->GetStatistics().CPUPrimitiveUpdateVisits, Expected);
			});
		};
		const auto Moved = Math::TranslationMatrix(FVector3(10.0, 0.0, 0.0));
		AddProxy();
		World.UpdatePrimitiveTransform(Id, Moved);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(World, Id);
		AddProxy();
		FlushRenderingCommands();
		EXPECT_TRUE(World.GetPrimitiveSceneInfos().empty());
		Run();
		ASSERT_EQ(World.GetPrimitiveSceneInfos().size(), 1u);
		EXPECT_EQ(Info().GetProxy().GetLocalToWorld(), FMatrix(1.0));
		CheckVisits(1u);
		const auto Handle = Info().GPUSceneHandle;
		World.UpdatePrimitiveTransform(Id, Moved);
		World.UpdatePrimitiveTransform(Id, FMatrix(1.0));
		EXPECT_EQ(Run().UploadBytes, 0u);
		CheckVisits(1u);

		World.UpdatePrimitiveTransform(Id, Moved);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(World, Id);
		AddProxy();
		World.UpdatePrimitiveTransform(Id, Math::TranslationMatrix(FVector3(20.0, 0.0, 0.0)));
		Run();
		ASSERT_EQ(World.GetPrimitiveSceneInfos().size(), 1u);
		EXPECT_EQ(Info().GetIndex(), 0);
		EXPECT_NE(Info().GPUSceneHandle.Generation, Handle.Generation);
		EXPECT_EQ(Info().GetProxy().GetLocalToWorld()[3].x, 20.0);
		CheckVisits(2u);
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, SceneMutationHooksPatchTransformAndPrimitiveData)
	{
		Add(1); Run();
		(*Scene)->UpdatePrimitiveTransform(FPrimitiveComponentId{1}, Math::TranslationMatrix(FVector3(12.0, 0.0, 0.0)));
		EXPECT_EQ(Run().UploadBytes, sizeof(FPrimitiveSceneShaderData) + sizeof(FInstanceSceneShaderData));
		const auto Before = (*Scene)->GPUScene->GetPrimitiveSceneData()[Info().GetPersistentIndex().Index];
		FPrimitiveCustomData Custom; Custom.Values[3] = 9.f;
		(*Scene)->UpdatePrimitiveCustomData(FPrimitiveComponentId{1}, Custom);
		EXPECT_EQ(Run().UploadBytes, sizeof(FPrimitiveSceneShaderData));
		const auto& After = (*Scene)->GPUScene->GetPrimitiveSceneData()[Info().GetPersistentIndex().Index];
		EXPECT_EQ(After.Data[17].w, 9.f);
		EXPECT_TRUE(std::ranges::equal(std::span(Before.Data).first(FPrimitiveSceneShaderData::CustomDataOffset),
			std::span(After.Data).first(FPrimitiveSceneShaderData::CustomDataOffset)));
		Custom.Values[3] = std::numeric_limits<float>::quiet_NaN();
		(*Scene)->UpdatePrimitiveCustomData(FPrimitiveComponentId{1}, Custom);
		EXPECT_EQ(Run().UploadBytes, 0u);
		EXPECT_EQ(Info().GetProxy().GetCustomPrimitiveData().Values[3], 9.f);
	}

	TEST_F(FGPUSceneTests, FailedAndAbandonedGraphsRetryWithoutAcknowledgingDirtyData)
	{
		Add(1);
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
		{
			FRDGBuilder Graph;
			auto Pending = (*Scene)->GPUScene->Update(Graph);
			EXPECT_FALSE(Graph.GetGPUCompletion());
			EXPECT_GT(Pending.UploadBytes, 0u);
		}
		{
			FRDGBuilder Graph;
			auto Pending = (*Scene)->GPUScene->Update(Graph);
			FRDGBudget Budget; Budget.MaxPasses = 0; Graph.Configure({.Budget = Budget});
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
			EXPECT_FALSE(Graph.GetGPUCompletion());
			EXPECT_FALSE((*Scene)->GPUScene->CompleteUpdate(Graph, Pending));
		}
		});
		FlushRenderingCommands();
		EXPECT_GT(Run().UploadBytes, 0u);
		EXPECT_EQ(Run().UploadBytes, 0u);
		(*Scene)->UpdatePrimitiveCustomData(FPrimitiveComponentId{1}, [] { FPrimitiveCustomData Data; Data.Values[0] = 99.f; return Data; }());
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
		{
			(*Scene)->UpdateAllPrimitiveSceneInfos();
			FRDGBuilder Graph;
			auto Pending = (*Scene)->GPUScene->Update(Graph);
			EXPECT_EQ(Pending.UploadBytes, sizeof(FPrimitiveSceneShaderData));
			FRDGBudget Budget; Budget.MaxPasses = 0; Graph.Configure({.Budget = Budget});
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
			EXPECT_FALSE((*Scene)->GPUScene->CompleteUpdate(Graph, Pending));
		}
		});
		FlushRenderingCommands();
		EXPECT_EQ(Run().UploadBytes, sizeof(FPrimitiveSceneShaderData));
	}

	TEST_F(FGPUSceneTests, BufferGrowthPreservesInstanceMirrors)
	{
		auto* Proxy = Add(1, Sources({10})); Run();
		const auto Before = (*Scene)->GPUScene->GetInstanceSceneData()[0];
		Add(2); EXPECT_GT(Run().BufferRebuilds, 0u);
		EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span(&Before, 1)),
			std::as_bytes((*Scene)->GPUScene->GetInstanceSceneData().first(1))));
		Proxy->Source = Sources({10, 20, 30}); Dirty(EGPUSceneDirtyState::InstanceData);
		EXPECT_GT(Run().BufferRebuilds, 0u);
		EXPECT_EQ(Info().NumInstanceSceneDataEntries, 3u);
		EXPECT_EQ(Run().UploadBytes, 0u);
	}


	TEST_F(FGPUSceneTests, SceneMembershipReferenceRejectsRemovalAndSlotReuse)
	{
		Add(1); Run();
		FPrimitiveSceneInfoRef Borrow;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { Borrow = Info().GetSceneInfoRef(); EXPECT_EQ(Borrow.Resolve(), &Info()); });
		FlushRenderingCommands();
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1}); FlushRenderingCommands();
		Add(2); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { EXPECT_TRUE(Borrow.IsSceneBound()); EXPECT_FALSE(Borrow.Resolve()); });
		FlushRenderingCommands();
		Scene.reset(); FlushRenderingCommands();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { EXPECT_FALSE(Borrow.Resolve()); });
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, DynamicRangesReuseLogicalSlotsBeforeGPUCompletion)
	{
		Add(1); Run();
		FGPUSceneDynamicAllocation Reused;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& GPU = *(*Scene)->GPUScene;
			const auto Range = GPU.AllocateDynamicPrimitiveRange(2);
            auto OtherScene = CreateRenderResource<FGPUScene>();
            const auto OtherRange = OtherScene->AllocateDynamicPrimitiveRange(1);
            EXPECT_FALSE(OtherScene->WriteDynamicPrimitive(Range, 0, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
            OtherScene->ReleaseDynamicPrimitiveRange(OtherRange);
			EXPECT_NE(Range.PrimitiveOffset, Info().GetPersistentIndex().Index);
			EXPECT_NE(Range.InstanceOffset, Info().InstanceSceneDataOffset);
			EXPECT_TRUE(GPU.WriteDynamicPrimitive(Range, 0, Math::TranslationMatrix(FVector3(13.0, 0.0, 0.0)), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
			FRDGBuilder Upload; auto Transaction = GPU.Update(Upload);
			Upload.Execute(Executor.GetImmediateCommandList(), &Allocator); EXPECT_TRUE(GPU.CompleteUpdate(Upload, Transaction));
			const auto& Packed = GPU.GetInstanceSceneData()[Range.InstanceOffset];
			EXPECT_EQ(std::bit_cast<uint32>(Packed.Data[FInstanceSceneShaderData::HeaderOffset].x), Range.PrimitiveOffset);
			EXPECT_FLOAT_EQ(Packed.Data[12].x, 13.f);
			Backend.bCompleteImmediately = false;
			FRDGBuilder Drawing;
			const auto Buffer = GPU.GetResourceBuffers()[1];
			const auto Handle = Drawing.RegisterExternalBuffer(Buffer, "DynamicSharedRead", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Reads = Drawing.AllocParameters<FInstanceCullingDrawParams>();
			Reads->InstanceIds[Reads->Direct] = Drawing.CreateUniformBuffer(FInstanceIdShaderParameters{Drawing.CreateSRV(Handle)});
			Drawing.AddPass("DrawingUsesDynamicRange", ERDGPassType::Graphics, Reads,
				[](FRHICommandListImmediate&, const FInstanceCullingDrawParams&) {});
			Drawing.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			ASSERT_TRUE(Drawing.GetGPUCompletion()); EXPECT_FALSE(Drawing.GetGPUCompletion().IsComplete());
			GPU.ReleaseDynamicPrimitiveRange(Range);
			Reused = GPU.AllocateDynamicPrimitiveRange(2);
			EXPECT_FALSE(Drawing.GetGPUCompletion().IsComplete());
			EXPECT_NE(Reused.Id, Range.Id);
			EXPECT_FALSE(GPU.WriteDynamicPrimitive(Range, 0, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
			EXPECT_EQ(Reused.PrimitiveOffset, Range.PrimitiveOffset); EXPECT_EQ(Reused.InstanceOffset, Range.InstanceOffset);
			EXPECT_TRUE(GPU.WriteDynamicPrimitive(Reused, 0, Math::TranslationMatrix(FVector3(47.0, 0.0, 0.0)), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
			for (const auto& Signal : Backend.Signals) if (!Signal.IsComplete()) EXPECT_TRUE(Backend.Timeline.ObserveCompleted(Signal));
			Backend.bCompleteImmediately = true;
		});
		FlushRenderingCommands();
		EXPECT_GT(Run().UploadBytes, 0u);
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			EXPECT_FLOAT_EQ((*Scene)->GPUScene->GetInstanceSceneData()[Reused.InstanceOffset].Data[12].x, 47.f);
			(*Scene)->GPUScene->ReleaseDynamicPrimitiveRange(Reused);
		});
		FlushRenderingCommands(); EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, DynamicReleaseDuringAbandonedUpdatePreservesDirtyUploads)
	{
		Add(1); Run();
		FGPUSceneDynamicAllocation Reused;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& GPU = *(*Scene)->GPUScene;
			const auto Range = GPU.AllocateDynamicPrimitiveRange(1);
			EXPECT_TRUE(GPU.WriteDynamicPrimitive(Range, 0, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
			{
				FRDGBuilder Abandoned; const auto Pending = GPU.Update(Abandoned);
				GPU.ReleaseDynamicPrimitiveRange(Range);
				EXPECT_FALSE(Abandoned.GetGPUCompletion());
			}
			Reused = GPU.AllocateDynamicPrimitiveRange(1);
			EXPECT_EQ(Reused.PrimitiveOffset, Range.PrimitiveOffset); EXPECT_EQ(Reused.InstanceOffset, Range.InstanceOffset);
			EXPECT_TRUE(GPU.WriteDynamicPrimitive(Reused, 0, Math::TranslationMatrix(FVector3(19.0, 0.0, 0.0)), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
		});
		FlushRenderingCommands(); EXPECT_GT(Run().UploadBytes, 0u);
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { (*Scene)->GPUScene->ReleaseDynamicPrimitiveRange(Reused); });
		FlushRenderingCommands(); EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, DynamicContextKeepsSceneStorageAliveAfterSceneTeardownAndReleasesFromGameThread)
	{
		Add(1); Run();
		std::unique_ptr<FGPUSceneDynamicContext> Submission;
		std::weak_ptr<FGPUScene> Lifetime;
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			std::array<FDynamicMeshBatch, 1> Rows{};
			Rows.front().WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
			Lifetime = (*Scene)->GPUScene;
			Submission = std::make_unique<FGPUSceneDynamicContext>((*Scene)->GPUScene);
			FGPUSceneView Data;
			ASSERT_TRUE(BindBatches(Data, *Submission, 0, Rows));
			ASSERT_TRUE(Data.Context); EXPECT_TRUE(Data.Context->IsUsingPersistentGPUScene());
			EXPECT_EQ(&Data.Context->GetGPUScene(), (*Scene)->GPUScene.get());
			EXPECT_NE(Data.FirstDynamicInstance, Info().InstanceSceneDataOffset);
		});
		FlushRenderingCommands(); Scene.reset(); FlushRenderingCommands();
		EXPECT_FALSE(Lifetime.expired());
		Submission.reset(); FlushRenderingCommands(); FlushRenderingCommands(); EXPECT_TRUE(Lifetime.expired());
	}

	TEST_F(FGPUSceneTests, PersistentSlotsReuseBeforeGPUCompletionAndRejectStaleGenerations)
	{
		Backend.bCompleteImmediately = false;
		Add(1); Run();
		EXPECT_EQ(Run().UploadBytes, 0u);
		const auto OldHandle = Info().GPUSceneHandle;
		const auto OldOffset = Info().InstanceSceneDataOffset;
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1});
		Add(2); Run();
		EXPECT_TRUE(std::ranges::any_of(Backend.Signals, [](const auto& Signal) { return !Signal.IsComplete(); }));
		EXPECT_EQ(Info().GetPersistentIndex(), OldHandle.PersistentPrimitiveIndex);
		EXPECT_EQ(Info().InstanceSceneDataOffset, OldOffset);
		EXPECT_NE(Info().GPUSceneHandle.Generation, OldHandle.Generation);
		EXPECT_FALSE(Request(OldHandle, EGPUSceneDirtyState::All));
		for (const auto& Signal : Backend.Signals) if (!Signal.IsComplete()) EXPECT_TRUE(Backend.Timeline.ObserveCompleted(Signal));
	}
}
}
