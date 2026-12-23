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
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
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
        static auto SetCommands(FParallelMeshDrawCommandPass& Pass, FMeshCommandOneFrameArray Commands) -> void
        { Pass.VisibleMeshDrawCommands = std::move(Commands); Pass.bFinalized = true; }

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
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void override
			{ auto& Bytes = static_cast<FSceneBuffer*>(Buffer)->Bytes; std::ranges::copy(Data, Bytes.begin() + Offset); WrittenBytes += Data.size(); }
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
        auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override {}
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
				Capabilities.bSupportsIndirectDraw = true;
				Capabilities.bSupportsIndirectDispatch = true;
				PublishCapabilities(Capabilities);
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
			uint32 ShaderCreationCount = 0;
			auto RHICreateShader(const FRHIShaderCreateDesc& Desc) noexcept -> FShaderRHIRef override
			{
				++ShaderCreationCount;
				return MakeRefCount<FRHIShader>(Desc);
			}
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
			{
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
		auto PrepareStaticGPUScene(const FPreparedStaticMeshView& Prepared, FGPUSceneDynamicContext& Context)
			-> FGPUScenePrimitiveCollector
		{
			std::vector<uint32> DirectIds;
			auto Result = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
			return Result.Records.size() == Prepared.Primitives.size() && (DirectIds.empty() || UploadDirectIds(Context, DirectIds))
				? Result : FGPUScenePrimitiveCollector{};
		}
		auto Info(uint32 Index = 0) -> FPrimitiveSceneInfo& { return *(*Scene)->GetPrimitiveSceneInfos()[Index]; }
		auto Dirty(EGPUSceneDirtyState Value) -> void
		{
			EnqueueRenderCommand("GPUSceneTest", [&, Value](FRHICommandListImmediate&) { Info().RequestGPUSceneUpdate(Value); });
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
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[0]), Params.GPUScenePrimitiveSceneData->Buffer);
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[1]), Params.GPUSceneInstanceSceneData->Buffer);
			EXPECT_EQ(Graph.FindExternalBuffer(Buffers[2]), Params.GPUSceneInstancePayloadData->Buffer);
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
			ASSERT_TRUE(Processor.PrepareShaders(Batch, Compiled, Shaders));
			EXPECT_EQ(RHI.ShaderCreationCount, 0u);
			const auto Declaration = MakeRefCount<FDeclaration>();
			FMeshPassShaderBindings Pipeline;
			ASSERT_TRUE(Processor.PreparePipeline(Batch, Shaders, Declaration, Pipeline));
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);
			const auto Layout = Pipeline.GetState().PipelineLayout;
			ASSERT_TRUE(Layout);
			FGraphicsPipelineStateInitializer Initializer;
			ASSERT_TRUE(Processor.BuildPSOInitializer(Batch, Shaders, Declaration, Initializer));
			EXPECT_EQ(Initializer.PipelineLayout, *Layout);
			ASSERT_TRUE(Processor.PrepareShaders(Batch, Compiled, Shaders));
			ASSERT_TRUE(Processor.PreparePipeline(Batch, Shaders, Declaration, Pipeline));
			EXPECT_EQ(Pipeline.GetState().PipelineLayout, Layout);
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);

			const auto Invalid = Processor.PrepareShaders(Batch, nullptr, Shaders);
			ASSERT_FALSE(Invalid);
			EXPECT_FALSE(Shaders.MaterialShaders);
			EXPECT_EQ(Invalid.error(), "Mesh pass requires a material shader map.");
			EXPECT_EQ(RHI.ShaderCreationCount, 2u);
		});
		FlushRenderingCommands();
	}
#endif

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
		ASSERT_TRUE(Instance.Build(17, 2, 24, {88}, Transform, Bounds));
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
			EXPECT_EQ(First.GPUSceneInstanceSceneData->Buffer, Again.GPUSceneInstanceSceneData->Buffer);
			EXPECT_NE(First.GPUSceneInstanceSceneData->Buffer, Second.GPUSceneInstanceSceneData->Buffer);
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
			EXPECT_EQ(FirstGraph.FindExternalBuffer(OldBuffers[1]), First.GPUSceneInstanceSceneData->Buffer);
			GPU.ReleaseDynamicPrimitiveRange(Allocation);
			GPU.ReleaseRHI();
			FRDGBuilder EmptyGraph;
			const auto Empty = GPU.GetShaderParameters(EmptyGraph);
			EXPECT_FALSE(Empty.GPUSceneInstanceSceneData);
			EXPECT_EQ(Empty.GPUSceneNumAllocatedInstances, 0u);
			EXPECT_EQ(FirstGraph.FindExternalBuffer(OldBuffers[1]), First.GPUSceneInstanceSceneData->Buffer);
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
			EXPECT_EQ(Read.GPUSceneInstanceSceneData->Buffer, Graph->FindExternalBuffer(GPU.GetResourceBuffers()[1]));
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
			FGPUSceneDynamicContext Submission;
			FResolvedStaticMeshView View; View.GPUScenePrimitives.Context = &Submission;
			View.DirectInstanceIds = Graph.RegisterExternalBuffer(Ids, "Direct", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			const auto Shared = Graph.CreateUniformBuffer(FGPUSceneResourceParameters::Register(Graph, Set, 0, 0, 0));
			const auto First = View.GetInstanceCullingDrawParams(Graph, Shared);
			ASSERT_TRUE(First.Scene->GPUScenePrimitiveSceneData); ASSERT_TRUE(First.InstanceIds[First.Direct]->GPUSceneInstanceIds->Buffer);
			EXPECT_EQ(First.InstanceIds[First.Direct]->GPUSceneInstanceIds->Buffer, Graph.FindExternalBuffer(Ids));
			// Independent pass ID lists do not accumulate into a receiver/cascade-shaped fixed array.
			for (int Index = 0; Index < 64; ++Index)
			{
				const auto Other = MakeBuffer(); View.DirectInstanceIds = Graph.RegisterExternalBuffer(Other, "Other", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				const auto Parameters = View.GetInstanceCullingDrawParams(Graph, Shared);
				ASSERT_TRUE(Parameters.InstanceIds[Parameters.Direct]->GPUSceneInstanceIds->Buffer);
				EXPECT_EQ(Parameters.Scene->GPUSceneInstanceSceneData->Buffer, First.Scene->GPUSceneInstanceSceneData->Buffer);
				EXPECT_EQ(Parameters.InstanceIds[Parameters.Direct]->GPUSceneInstanceIds->Buffer, Graph.FindExternalBuffer(Other));
			}
			FRDGBuilder Conflict;
			View.DirectInstanceIds = nullptr;
			Conflict.RegisterExternalBuffer(Set[0], "ConflictingRead", ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			EXPECT_DEATH((void)FGPUSceneResourceParameters::Register(Conflict, Set, 0, 0, 0), "external contract conflict");
		});
		FlushRenderingCommands();
	}

	static auto AddGPUSceneDraw(FPreparedStaticMeshView& View, const FPrimitiveSceneInfo* Info = nullptr, uint32 Count = 1)
		-> FPreparedStaticMeshPrimitive&
	{
		auto Description = std::make_shared<FMeshDrawDescription>();
		Description->PipelineKey.FactoryKey = FStaticMeshBatchBinding{}.GetFactoryKey();
		Description->Geometry.InstanceCount = Count;
		View.Opaque.push_back({.Command = Description, .PrimitiveIndex = static_cast<uint32>(View.Primitives.size())});
		auto& Primitive = View.Primitives.emplace_back();
		Primitive.GPUSceneInstanceCount = Count;
		if (Info)
		{
			Primitive.PrimitiveIdMode = EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo;
			Primitive.PersistentPrimitiveIndex = Info->GetPersistentIndex();
			Primitive.SceneInfo = Info->GetSceneInfoRef();
		}
		return Primitive;
	}

	TEST_F(FGPUSceneTests, FamilyCommitsSeparateCollectorsAndPublishesOnceAfterSuccessfulExecution)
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

				FPreparedStaticMeshView Left, Right;
				AddGPUSceneDraw(Left, &Info()).InstanceSceneDataId = {7};
				AddGPUSceneDraw(Right, &Info()).InstanceSceneDataId = {8};
				AddGPUSceneDraw(Left);
				AddGPUSceneDraw(Right);
				FResolvedStaticMeshView FirstView, SecondView;
				std::vector<uint32> LeftIds, RightIds;
				FirstView.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Left, Family, &LeftIds);
				SecondView.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Right, Family, &RightIds);
				ASSERT_EQ(FirstView.GPUScenePrimitives.Context, &Family);
				ASSERT_EQ(SecondView.GPUScenePrimitives.Context, &Family);
				ASSERT_EQ(LeftIds.size(), 2u);
				ASSERT_EQ(RightIds.size(), 2u);
				EXPECT_NE(LeftIds[0], RightIds[0]);
				EXPECT_NE(LeftIds[1], RightIds[1]);
				EXPECT_EQ(GPU->GetInstanceSceneData().size(), 4u);
				ASSERT_TRUE(Family.Upload(Graph));
				EXPECT_EQ(Family.GetAttributeUploadRanges(), 3u);
				FirstView.DirectInstanceIds = Family.UploadInstanceIds(Graph, LeftIds);
				SecondView.DirectInstanceIds = Family.UploadInstanceIds(Graph, RightIds);
				FSceneUniformBuffer SceneUniforms;
				SceneUniforms.Set(*GPU);
				const auto SceneUniformBuffer = SceneUniforms.GetBuffer(Graph);
				const auto FirstDraw = FirstView.GetInstanceCullingDrawParams(Graph, SceneUniformBuffer);
				const auto SecondDraw = SecondView.GetInstanceCullingDrawParams(Graph, SceneUniformBuffer);
				ASSERT_TRUE(FirstDraw.Scene.operator->());
				EXPECT_TRUE(Graph.ContainsUniformBuffer(FirstDraw.Scene.operator->()));
				EXPECT_EQ(FirstDraw.Scene.operator->(), SecondDraw.Scene.operator->());
				EXPECT_NE(FirstDraw.InstanceIds[FirstDraw.Direct]->GPUSceneInstanceIds->Buffer,
					SecondDraw.InstanceIds[SecondDraw.Direct]->GPUSceneInstanceIds->Buffer);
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
					EXPECT_EQ(Graph.FindExternalBuffer(GPU->GetResourceBuffers()[1]), SceneUniformBuffer->GPUSceneInstanceSceneData->Buffer);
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
			FPreparedStaticMeshView Prepared;
			FPreparedStaticMeshPrimitive Primitive;
			Primitive.GPUSceneInstanceCount = 3;
			Primitive.PrimitiveId = FPrimitiveComponentId{1}; Primitive.BatchId = 901;
			Primitive.PrimitiveIdMode = EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo;
			Primitive.PersistentPrimitiveIndex = Info().GetPersistentIndex();
			Primitive.WorldBounds = Info().GetWorldBounds();
			Prepared.Primitives.push_back(Primitive);
			auto Description = std::make_shared<FMeshDrawDescription>();
			Description->PipelineKey.FactoryKey = FStaticMeshBatchBinding{}.GetFactoryKey();
			Description->Geometry.InstanceCount = 3;
			FPreparedStaticMeshDraw Draw; Draw.Command = Description;
			Prepared.Opaque.push_back(Draw);
			FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
			std::vector<uint32> DirectIds;
			auto Data = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
			const auto Buffers = Context.GetGPUScene().GetResourceBuffers();
			const std::array References{Buffers[0]->GetRefCount(), Buffers[1]->GetRefCount(), Buffers[2]->GetRefCount()};
			const auto UploadedIds = UploadDirectIds(Context, DirectIds);
			for (size_t Index = 0; Index < Buffers.size(); ++Index)
				EXPECT_EQ(Buffers[Index]->GetRefCount(), References[Index]);
			ASSERT_TRUE(UploadedIds);
			ASSERT_EQ(Data.Records.size(), 1u); ASSERT_TRUE(Data.Context);
			EXPECT_EQ(&Data.Context->GetGPUScene(), (*Scene)->GPUScene.get());
			EXPECT_EQ(Data.Records[0].InstanceId, Info().InstanceSceneDataOffset);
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
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto& Ids = static_cast<FSceneBuffer*>(UploadedIds.GetReference())->Bytes;
			ASSERT_GE(Ids.size(), 3 * sizeof(uint32));
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				uint32 Value; std::memcpy(&Value, Ids.data() + Index * sizeof(uint32), sizeof(uint32));
				EXPECT_EQ(Value, Data.Records[0].InstanceId);
			}
			Prepared.Primitives[0].PersistentPrimitiveIndex = {};
			FGPUSceneDynamicContext Invalid((*Scene)->GPUScene);
			EXPECT_TRUE(PrepareStaticGPUScene(Prepared, Invalid).Records.empty());
			Prepared.Primitives[0].PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
			Prepared.Primitives[0].LocalToWorld = Math::TranslationMatrix(FVector3(13.0, 0.0, 0.0));
			FGPUSceneDynamicContext Standalone;
			auto Scoped = PrepareStaticGPUScene(Prepared, Standalone);
			ASSERT_EQ(Scoped.Records.size(), 1u); ASSERT_TRUE(Scoped.Context);
			EXPECT_NE(&Scoped.Context->GetGPUScene(), &Data.Context->GetGPUScene());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto& Packed = static_cast<FSceneBuffer*>(Scoped.Context->GetGPUScene().GetResourceBuffers()[1].GetReference())->Bytes;
			FInstanceSceneShaderData Instance; std::memcpy(&Instance, Packed.data(), sizeof(Instance));
			EXPECT_FLOAT_EQ(Instance.Data[12].x, 13.f);
		});
		FlushRenderingCommands();
		EXPECT_EQ(Run().UploadBytes, 0u);
	}

	TEST_F(FGPUSceneTests, CollectionBorrowsSubmissionAndCopiesOnlyRecords)
	{
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FPreparedStaticMeshView Prepared;
			AddGPUSceneDraw(Prepared);
			AddGPUSceneDraw(Prepared);
			AddGPUSceneDraw(Prepared);
			for (uint32 Index = 0; Index < 3; ++Index) Prepared.Opaque[Index].ResolvedIndex = Index;

			FGPUSceneDynamicContext Context{};
			FResolvedStaticMeshView View;
			View.Draws.resize(3);
			View.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Prepared, Context);
			auto& Collection = View.GPUScenePrimitives;
			ASSERT_EQ(Collection.Records.size(), 3u);
			ASSERT_TRUE(Collection.Context);
			EXPECT_EQ(Collection.Context, &Context);
			const auto Records = Collection.Records;
			EXPECT_TRUE(Records[0].HasInstanceId());
			EXPECT_TRUE(Records[1].HasInstanceId());
			EXPECT_TRUE(Records[2].HasInstanceId());
			{
				const auto Sources = RendererPrivate::BuildMeshDrawCommandCullingPayloads(Prepared, View);
				ASSERT_EQ(Sources.size(), 3u);
				EXPECT_EQ(Sources[0].SceneData, &Collection.Records[0]);
				EXPECT_EQ(Sources[1].SceneData, &Collection.Records[1]);
				EXPECT_EQ(Sources[2].SceneData, &Collection.Records[2]);
			}
			Collection = {};
			EXPECT_NE(Records[0].InstanceId, Records[2].InstanceId);
		});
		FlushRenderingCommands();
	}

	TEST_F(FGPUSceneTests, SubmissionCollectorUsesOrderedBatchesAndGraphScopedBindings)
	{
		Add(1); Run();
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& Commands = Executor.GetImmediateCommandList();
			auto GPU = (*Scene)->GPUScene;
			FGPUSceneDynamicContext Context{GPU};

			FPreparedStaticMeshView Prepared;
			AddGPUSceneDraw(Prepared);
			AddGPUSceneDraw(Prepared);
			std::vector<uint32> DirectIds;
			const auto Bytes = GPU->GetStatistics().UploadBytes;
			const auto First = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
			ASSERT_EQ(First.Records.size(), 2u);
			EXPECT_EQ(First.Records[1].InstanceId, First.Records[0].InstanceId + 1);
			const auto Old = GPU->GetInstanceSceneData()[First.Records[0].InstanceId];
			Prepared.Primitives[0].CustomInstanceData.Values[0] = 7.f;
			const auto Changed = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
			ASSERT_EQ(Changed.Records.size(), 2u);
			EXPECT_EQ(Changed.Records[1].InstanceId, Changed.Records[0].InstanceId + 1);
			EXPECT_NE(Changed.Records[0].InstanceId, First.Records[0].InstanceId);
			EXPECT_NE(Changed.Records[1].InstanceId, First.Records[1].InstanceId);
			EXPECT_FLOAT_EQ(GPU->GetInstancePayloadData()[First.Records[0].InstanceId].Values[0], 0.f);
			EXPECT_TRUE(std::ranges::equal(std::as_bytes(std::span(&Old, 1)), std::as_bytes(GPU->GetInstanceSceneData().subspan(First.Records[0].InstanceId, 1))));
			EXPECT_FLOAT_EQ(GPU->GetInstancePayloadData()[Changed.Records[0].InstanceId].Values[0], 7.f);
			EXPECT_EQ(GPU->GetStatistics().UploadBytes, Bytes);
			ASSERT_TRUE(UploadDirectIds(Context, DirectIds));
			EXPECT_EQ(First.Context, Changed.Context);
			EXPECT_NE(First.Records[0].InstanceIdOffset, Changed.Records[0].InstanceIdOffset);
			EXPECT_EQ(GPU->GetStatistics().InstanceIdBufferCreates, 1u);
			const auto Uploaded = GPU->GetStatistics().UploadBytes;
			FRDGBuilder Graph;
			EXPECT_FALSE(Context.Upload(Graph));
			const auto IdCount = DirectIds.size();
			EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds).Records.empty());
			EXPECT_EQ(DirectIds.size(), IdCount);
			EXPECT_EQ(Context.GetAttributeUploadRanges(), 0u);
			FGPUSceneDynamicContext IndependentContext;
			const auto Independent = FGPUScenePrimitiveCollector::Collect(Prepared, IndependentContext);
			ASSERT_TRUE(IndependentContext.Upload(Graph));
			EXPECT_GT(IndependentContext.GetAttributeUploadRanges(), 0u);
			Graph.Execute(Commands, &Allocator);
			ASSERT_TRUE(IndependentContext.RegisterGraphUse(Graph));
			EXPECT_EQ(GPU->GetStatistics().UploadBytes, Uploaded);
			ASSERT_EQ(Independent.Records.size(), 2u); EXPECT_NE(Independent.Context, &Context);
			EXPECT_NE(&Independent.Context->GetGPUScene(), GPU.get());
			FBufferRHIRef Extracted;
			FRDGBuilder PreviousGraph;
			const auto Previous = GPU->GetShaderParameters(PreviousGraph);
			ASSERT_TRUE(Previous.GPUSceneInstanceSceneData);
			PreviousGraph.QueueBufferExtraction(Previous.GPUSceneInstanceSceneData->Buffer, &Extracted, ERHIAccess::GraphicsShaderRead);
			auto* OldBuffer = GPU->GetResourceBuffers()[1].GetReference();
			EXPECT_EQ(PreviousGraph.FindExternalBuffer(OldBuffer), Previous.GPUSceneInstanceSceneData->Buffer);
			FGPUSceneDynamicContext Next{GPU};
			FPreparedStaticMeshView Larger;
			for (uint32 Index = 0; Index < 128; ++Index) AddGPUSceneDraw(Larger);
			ASSERT_TRUE(FGPUScenePrimitiveCollector::Collect(Larger, Next).Context);
			FRDGBuilder Growth;
			ASSERT_TRUE(Next.Upload(Growth));
			const auto Updated = GPU->GetShaderParameters(Growth);
			ASSERT_TRUE(Updated.GPUSceneInstanceSceneData);
			EXPECT_GT(Updated.GPUSceneInstanceSceneData->Size, Previous.GPUSceneInstanceSceneData->Size);
			EXPECT_EQ(GPU->GetResourceBuffers()[1].GetReference(), OldBuffer);
			Growth.Execute(Commands, &Allocator);
			ASSERT_TRUE(Next.RegisterGraphUse(Growth));
			EXPECT_NE(GPU->GetResourceBuffers()[1].GetReference(), OldBuffer);
			EXPECT_EQ(Growth.FindExternalBuffer(GPU->GetResourceBuffers()[1]), Updated.GPUSceneInstanceSceneData->Buffer);
			PreviousGraph.Execute(Commands, &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Extracted.GetReference(), OldBuffer);

			auto OtherGPU = CreateRenderResource<FGPUScene>();
			FGPUSceneDynamicContext OtherContext{OtherGPU};
			const auto Other = FGPUScenePrimitiveCollector::Collect(Prepared, OtherContext);
			ASSERT_EQ(Other.Records.size(), 2u); EXPECT_EQ(&Other.Context->GetGPUScene(), OtherGPU.get());
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, MixedDrawsPreserveInstanceOrderWithinSubmission)
    {
        Add(1); Run();
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
            FPreparedStaticMeshView Prepared;

            AddGPUSceneDraw(Prepared, nullptr, 2);
            AddGPUSceneDraw(Prepared, &Info());
            AddGPUSceneDraw(Prepared);
            std::vector<uint32> DirectIds;
            auto Data = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
            ASSERT_EQ(Data.Records.size(), 3u);
            const auto& First = Data.Records[0];
            const auto& Persistent = Data.Records[1];
            const auto& Last = Data.Records[2];
            EXPECT_EQ(First.InstanceId + 1, Last.InstanceId);
            EXPECT_EQ(Persistent.InstanceId, Info().InstanceSceneDataOffset);
            EXPECT_NE(First.InstanceId, Persistent.InstanceId);
            EXPECT_EQ(Persistent.InstanceIdOffset, First.InstanceIdOffset + 2);
            EXPECT_EQ(Last.InstanceIdOffset, First.InstanceIdOffset + 3);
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

	TEST_F(FGPUSceneTests, FailedCollectorReturnsEntireRangeWithoutPublishingIds)
	{
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGPUSceneDynamicContext Context;
			FPreparedStaticMeshView Prepared;
			AddGPUSceneDraw(Prepared);
			AddGPUSceneDraw(Prepared).CustomInstanceData.Values[0] = std::numeric_limits<float>::quiet_NaN();
			std::vector<uint32> DirectIds;
			EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds).Records.empty());
			EXPECT_TRUE(DirectIds.empty());
			Prepared.Primitives[1].CustomInstanceData = {};
			const auto Retry = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
			ASSERT_EQ(Retry.Records.size(), 2u);
			EXPECT_EQ(Context.GetGPUScene().GetInstanceSceneData().size(), 2u);
			EXPECT_EQ(DirectIds, (std::vector<uint32>{0, 1}));
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, InvalidDrawsFailBeforeDynamicAllocation)
    {
        Add(1); Run();
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            auto GPU = (*Scene)->GPUScene;
            FGPUSceneDynamicContext Context{GPU};
            const auto Before = GPU->GetInstanceSceneData().size();
            FPreparedStaticMeshView Prepared;
            std::vector<uint32> DirectIds;
            AddGPUSceneDraw(Prepared, nullptr, UINT32_MAX);
            EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds).Records.empty());
            EXPECT_EQ(GPU->GetInstanceSceneData().size(), Before);
            Prepared = {};
            AddGPUSceneDraw(Prepared);
            AddGPUSceneDraw(Prepared, &Info()).InstanceSceneDataId = {999};
            EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds).Records.empty());
            EXPECT_EQ(GPU->GetInstanceSceneData().size(), Before);
            Prepared.Primitives.back().InstanceSceneDataId = {};
            const auto Retry = FGPUScenePrimitiveCollector::Collect(Prepared, Context, &DirectIds);
            ASSERT_EQ(Retry.Records.size(), 2u);
            EXPECT_EQ(Retry.Records[0].InstanceIdOffset, 0u);
            EXPECT_EQ(GPU->GetInstanceSceneData().size(), Before + 1);
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, PersistentRunsPreserveDrawOrderWithoutDynamicAllocation)
	{
		Add(1, Sources({10, 20, 30, 40}));
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
			FPreparedStaticMeshView Prepared;
			auto Runs = std::make_shared<FMeshInstanceRuns>();
			Runs->Runs = {{{30}, 3}, {{10}, 1}};
			Runs->NumInstances = 4;
			AddGPUSceneDraw(Prepared, &Info()).InstanceRuns = Runs;
			EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context).Records.empty());
			Runs->Runs[0].NumInstances = 2;
			Runs->NumInstances = 3;
			using namespace RendererPrivate;
			FResolvedStaticMeshView Resolved;
			// A direct pass consumes both ranges and individual ISM draws in source order.
			for (uint32 Id : {40u, 10u, 20u})
			{
				AddGPUSceneDraw(Prepared, &Info()).InstanceSceneDataId = {Id};
				Prepared.Opaque.back().ResolvedIndex = Prepared.Opaque.back().PrimitiveIndex;
			}
			auto& Commands = Executor.GetImmediateCommandList();
			Resolved.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Prepared, Context);
			ASSERT_EQ(Resolved.GPUScenePrimitives.Records.size(), 4u);
			FRDGBuilder SetupGraph;
			ASSERT_TRUE(Context.Upload(SetupGraph));
			const auto& Data = Resolved.GPUScenePrimitives.Records[0];
			EXPECT_EQ(Data.RangeInstanceCount, 3u);
			for (const auto& Entry : Resolved.GPUScenePrimitives.Records)
				EXPECT_EQ(Entry.InstanceIdOffset, INDEX_NONE_U32);
			EXPECT_EQ(Data.InstanceIdOffset, INDEX_NONE_U32);
			EXPECT_EQ(Context.GetGPUScene().GetInstanceSceneData().size(), 4u);
			FMeshDrawCommand Command;
			Command.bCached = Command.bFinalized = true;
			auto& Pass = Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer);
			for (const auto& Draw : Prepared.Opaque)
			{
				Resolved.Draws.emplace_back().bReady = Draw.ResolvedIndex != 2;
				Pass.AddCachedMeshDrawCommand(Command, {});
			}
			ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Prepared, Resolved, Context, false, 4));
			ASSERT_TRUE(Resolved.DirectInstanceIds);
			EXPECT_TRUE(Pass.GetSetupTask().IsValid());
			EXPECT_TRUE(Pass.GetSetupTask().IsCompleted());
			ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 3u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[1].PrimitiveIdBufferOffset, 3u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[2].PrimitiveIdBufferOffset, 4u);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[0].InstanceIdStream, FInstanceCullingDrawParams::Direct);
			EXPECT_EQ(Pass.GetMeshDrawCommands()[0].PrimitiveIdBufferOffset, 0u);
			FBufferRHIRef Extracted;
			SetupGraph.QueueBufferExtraction(Resolved.DirectInstanceIds, &Extracted, ERHIAccess::GraphicsShaderRead);
			SetupGraph.Execute(Commands, &Allocator);
			ASSERT_TRUE(Context.RegisterGraphUse(SetupGraph));
			ASSERT_TRUE(Extracted);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Base = Info().InstanceSceneDataOffset;
			const std::array Expected{Base + 2, Base + 3, Base, Base + 3, Base + 1};
			const auto& Bytes = static_cast<FSceneBuffer*>(Extracted.GetReference())->Bytes;
			ASSERT_GE(Bytes.size(), sizeof(Expected));
			EXPECT_TRUE(std::ranges::equal(std::span(Bytes).first(sizeof(Expected)), std::as_bytes(std::span(Expected))));
		});
		FlushRenderingCommands();
	}

    TEST_F(FGPUSceneTests, PersistentDrawRejectsRemovedAndReusedSceneSlots)
    {
        Add(1); Run();
        FPreparedStaticMeshView Prepared;
        const auto Old = Info().GPUSceneHandle;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) { AddGPUSceneDraw(Prepared, &Info()); });
        FlushRenderingCommands();
        FSceneInterfaceTestAccess::RemovePrimitiveProxy(**Scene, FPrimitiveComponentId{1});
        FlushRenderingCommands(); Add(2); Run();
        ASSERT_EQ(Info().GetPersistentIndex(), Old.PersistentPrimitiveIndex);
        EXPECT_NE(Info().GPUSceneHandle.Generation, Old.Generation);
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FGPUSceneDynamicContext Context{(*Scene)->GPUScene};
            EXPECT_TRUE(FGPUScenePrimitiveCollector::Collect(Prepared, Context).Records.empty());
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, ParallelMeshPassDispatchAggregatesSourcesAndValidatesRanges)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FMeshCommandOneFrameArray Commands(2);
            Commands[0].NumSourceDraws = 64; Commands[0].SourceDrawIndex = 10;
            Commands[1].NumSourceDraws = 3; Commands[1].SourceDrawIndex = 42;
            FParallelMeshDrawCommandPass Pass;
            FMeshDrawCommandPassTestAccess::SetCommands(Pass, std::move(Commands));
            FMeshDrawCommandPassStats Statistics;
            const auto Plain = Pass.Draw(Executor.GetImmediateCommandList());
            const auto Result = Pass.Draw(Executor.GetImmediateCommandList(), {}, nullptr, &Statistics);
            EXPECT_FALSE(Result.bComplete); EXPECT_EQ(Result.Attempted, 67u); EXPECT_EQ(Result.Rejected, 67u);
            EXPECT_EQ(Plain.Attempted, Result.Attempted); EXPECT_EQ(Plain.Rejected, Result.Rejected);
            EXPECT_EQ(Result.NativeSubmissions, 0u);
            ASSERT_EQ(Statistics.DrawData.size(), 2u);
            EXPECT_EQ(Statistics.DrawData[0].SourceDrawIndex, 10u); EXPECT_EQ(Statistics.DrawData[0].NumSourceDraws, 64u);
            EXPECT_EQ(Statistics.DrawData[1].SourceDrawIndex, 42u); EXPECT_FALSE(Statistics.DrawData[1].bSucceeded);
            FMeshDrawCommandPassStats SubsetStats;
            const auto Subset = Pass.Draw(Executor.GetImmediateCommandList(), 1, 1, {}, nullptr, &SubsetStats);
            EXPECT_EQ(Subset.Attempted, 3u); ASSERT_EQ(SubsetStats.DrawData.size(), 1u);
            EXPECT_EQ(SubsetStats.DrawData[0].SourceDrawIndex, 42u);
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
            const auto CullingResult = Context->SubmitDrawCommands(Pass.GetMeshDrawCommands(), {}, 0, 2,
                Executor.GetImmediateCommandList(), nullptr, &CullingStats);
            EXPECT_EQ(CullingResult.Rejected, Plain.Rejected); ASSERT_EQ(CullingStats.DrawData.size(), 2u);
            EXPECT_EQ(CullingStats.DrawData[1].SourceDrawIndex, 42u);

        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, ColdParallelDrawRecordingMatchesSerialRangesSourcesAndCounters)
    {
        using namespace RendererPrivate;
        FRHIPipelineCompileBackend CompileBackend{
            .FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
            .FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
            .CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return MakeRefCount<FRHIGraphicsPipelineState>(); },
            .CreateCompute = [](const auto&, const auto&) -> FComputePipelineStateRHIRef { return {}; }
        };
        auto Capabilities = *RHI.RHIGetCapabilities();
        Capabilities.MaxColorAttachments = 1;
        RHI.InitializePipelineStateCache(Capabilities, std::move(CompileBackend));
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
            FMeshPassShaderBindings Pipeline;
            {
                const auto FirstDeclaration = MakeRefCount<FDeclaration>();
                FMeshPassShaderBindings First(EMeshPipelinePass::Forward,
                    MeshDesc.MakeMinimalInitializer(VertexShader, FragmentShader, FirstDeclaration, std::make_shared<const FPipelineLayoutDesc>()));
                MeshDesc.RenderTargets.ColorAttachments[0].RenderTarget.Format = EPixelFormat::BGRA8_UNORM;
                MeshDesc.RenderTargets.ColorAttachments[0].RenderTarget.NumSamples = 4;
                auto Initializer = MeshDesc.MakeMinimalInitializer(VertexShader, FragmentShader, Declaration, std::make_shared<const FPipelineLayoutDesc>());
                Pipeline = FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer);
                EXPECT_EQ(Pipeline.GetPipelineId(), First.GetPipelineId());
                EXPECT_EQ(Pipeline.GetState().AsGraphicsPipelineStateInitializer().VertexDeclaration, FirstDeclaration.GetReference());
                Initializer.bEnableAlphaToCoverage = true;
                EXPECT_NE(Pipeline.GetPipelineId(), FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer).GetPipelineId());
                Initializer.bEnableAlphaToCoverage = false;
                auto ChangedLayout = std::make_shared<FPipelineLayoutDesc>();
                ChangedLayout->PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 4});
                Initializer.PipelineLayout = ChangedLayout;
                EXPECT_NE(Pipeline.GetPipelineId(), FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer).GetPipelineId());
            }
            // The shared PSO still owns its original declaration after the first publisher exits.
            ASSERT_TRUE(Pipeline.GetState().VertexDeclaration);
            EXPECT_EQ(Pipeline.GetState().AsGraphicsPipelineStateInitializer().VertexDeclaration, Pipeline.GetState().VertexDeclaration.GetReference());
            std::vector<FMeshDrawCommand> Draws(Count);
            FMeshCommandOneFrameArray Visible;
            for (uint32 Index = 0; Index < Count; ++Index) {
                auto& Draw = Draws[Index]; Draw.bFinalized = true; Draw.CachedPipelineId = Pipeline.GetPipelineId();
                Draw.VertexBindings.Shader = Shader;
                Draw.DrawParameters = FRHIDrawArguments{.VertexCount = 3, .FirstVertex = Index * 3};
                FVisibleMeshDrawCommand Item;
                Item.Command = &Draw; Item.SourceDrawIndex = Index;
                Item.NumSourceDraws = Index % 5 + 1; Item.bSourceReady = Index % 17 != 0;
                Visible.push_back(Item);
            }
            // Recording must work after the preparation object has been released.
            Pipeline = {};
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
                Parent.Transition(std::array{FRHITransitionInfo::Whole(Color, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite)});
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
                    EXPECT_EQ(Data.SourceDrawIndex, Source); EXPECT_EQ(Data.NumSourceDraws, Source % 5 + 1);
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

            // The complete pass must hand off both children before their setup prerequisite fires.
            Tasks::FTaskEvent Gate("Test.DelayMeshSetup");
            FMeshDrawCommandPassTestAccess::DelayCompaction(Pass, Gate);
            FRDGBuilder Graph;
            auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
            Params->Output[0] = {Graph.RegisterExternalTexture(Color, "Delayed", ERHIAccess::Discard,
                ERHIAccess::ColorAttachmentReadWrite), {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
            FMeshDrawCommandPassStats Stats;
            bool bPublished = false;
            Graph.AddParallelRasterPass("DelayedMesh", Params, [&](FRHICommandListImmediate& Commands,
                const FRenderTargetBindingSlots&, FRHIParallelRenderPassRef Info) {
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
            }, {});
            Replay.FirstVertices.clear();
            Graph.Execute(DrawExecutor.GetImmediateCommandList());
            DrawExecutor.Submit(ERHISubmitFlags::None);
            EXPECT_TRUE(bPublished);
            EXPECT_EQ(Stats.DrawData.size(), 3u);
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

    TEST_F(FParallelRecordingTests, AbandonedParallelRecordingGroupDrainsRegisteredWork)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("AbandonedRecordingGroup", [](FRHICommandListImmediate&) {
            ASSERT_EQ(GDynamicRHI, nullptr);
            FRHICommandList Parent;
            Parent.SwitchPipeline(ERHIPipeline::Graphics);
            Parent.BeginRenderPass({}, "AbandonedGroup");
            const auto Before = Parent.WaitAndGetNumRecordedCommands();
            Tasks::FTask Recording;
            {
                FParallelCommandListSet Set(FSceneView{}, Parent);
                Recording = Set.NewParallelCommandList("Test.AbandonedDraw", [](FRHISubCommandList& Child) { Child.FinishRecording(); });
            }
            EXPECT_TRUE(Recording.IsCompleted());
            EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), Before);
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
            Commands.Transition(std::array{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::None, ERHIAccess::GraphicsShaderRead)});
            const auto Resource = Graph.RegisterExternalBuffer(Buffer, "InstanceData", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
            const auto View = Graph.CreateSRV(Resource, 16, 64);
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
            P->InstanceIds[P->Visible] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Graph.RegisterExternalBuffer(Ids, "Ids", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead), 16, 64)});
            const auto SceneBuffer = Graph.FindExternalBuffer(Ids);
            P->Scene = Graph.CreateUniformBuffer(FGPUSceneResourceParameters{
                .GPUScenePrimitiveSceneData = Graph.CreateSRV(SceneBuffer, 32, 48),
                .GPUSceneInstanceSceneData = Graph.CreateSRV(SceneBuffer, 0, 16),
                .GPUSceneInstancePayloadData = Graph.CreateSRV(SceneBuffer, 64, 32)});
            P->InstanceIds[P->Direct] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{
                Graph.CreateSRV(SceneBuffer, 8, 32)});
            const auto UndeclaredView = Graph.CreateSRV(SceneBuffer, 32, 48);
            const auto UndeclaredScene = Graph.CreateUniformBuffer(*P->Scene.operator->());
            const auto Undeclared = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{P->InstanceIds[P->Direct]->GPUSceneInstanceIds});
            P->DrawIndirectArgsBuffer = FRDGBufferParameter{Graph.RegisterExternalBuffer(Arguments, "Args", ERHIAccess::IndirectArgumentRead, ERHIAccess::IndirectArgumentRead), 20, 80};
            P->InstanceDataByteOffset = 4; P->IndirectArgsByteOffset = 20;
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
                    ASSERT_TRUE(PrepareCompiledSurfaceMaterial(Shader, Layout, {}, {}, {}, {}, {}, Bindings,
                        ESurfaceBindingMode::MeshDrawCommand));
                    EXPECT_TRUE(Bindings.GetResources().empty());
                    ASSERT_EQ(Bindings.StaticBindings.size(), 3u);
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
                        EXPECT_EQ(Range.Offset + Range.Size, Stream->GPUSceneInstanceIds->Offset + Stream->GPUSceneInstanceIds->Size);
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
                    CheckOffset(Recorder, Batch, Data.InstanceIds[Data.Visible], Native.InstanceIdByteOffset, 20);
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
                EXPECT_EQ(Native.InstanceIdByteOffset, 4u);
                EXPECT_EQ(Native.IndirectArgsBuffer, Arguments.GetReference());
                EXPECT_EQ(Native.IndirectArgsByteOffset, 40u);
                EXPECT_EQ(Native.IndirectArgsByteSize, 60u);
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
            EXPECT_FALSE(CPUOnly.QueueDrawRDGIndirectArgsReadback(Graph, {}, {}, 64, Expected, {}, [] { return true; }));
            auto Buffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("StatsArgs", sizeof(Expected), 4, EBufferUsageFlags::SourceCopy));
            Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
            Executor.GetImmediateCommandList().Transition(std::array{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::None, ERHIAccess::TransferRead)});
            const auto Handle = Graph.RegisterExternalBuffer(Buffer, "StatsArgs", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
            const auto Producer = RDGTest::AddPass(Graph, "DrawProducer", ERDGPassType::Copy, RDGTest::FEmpty{},
                [&](FRHICommandListImmediate&) { bDrawRecorded = true; });
            std::shared_ptr<const FGPUCullingVisibilityQuery> Query;
            {
                FMeshDrawCommandStatsManager GPUOnly({.bGPUVisibility = true});
                EXPECT_FALSE(GPUOnly.CreatePassStats({})); EXPECT_FALSE(GPUOnly.CollectStats());
                Query = GPUOnly.QueueDrawRDGIndirectArgsReadback(Graph, {}, {Handle, 0, sizeof(Expected)}, 64, Expected, Producer, [&] { EXPECT_TRUE(bDrawRecorded); return false; });
                ASSERT_TRUE(Query); EXPECT_EQ(Query->GetState(), ERHIGPUReadbackState::Pending);
            }
            Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
            EXPECT_EQ(Query->GetState(), ERHIGPUReadbackState::Canceled);
            EXPECT_FALSE(Query->GetCounts());
            EXPECT_EQ(Graph.GetPasses().size(), 2u);
        });
        FlushRenderingCommands();
    }

    TEST_F(FGPUSceneTests, PreparedViewRequiresMatchingSubmissionEvenWithinOneScene)
    {
        using namespace RendererPrivate;
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FPreparedStaticMeshView Prepared; FResolvedStaticMeshView Resolved;
            const auto GPU = (*Scene)->GPUScene;
            auto Submission = std::make_shared<FGPUSceneDynamicContext>(GPU);
            auto Other = std::make_shared<FGPUSceneDynamicContext>(GPU);
            AddGPUSceneDraw(Prepared);
            Resolved.GPUScenePrimitives = FGPUScenePrimitiveCollector::Collect(Prepared, *Submission);
            ASSERT_EQ(Resolved.GPUScenePrimitives.Context, Submission.get());
            FRDGBuilder DomainGraph;
            EXPECT_FALSE(SetupMeshDrawCommands(DomainGraph, Prepared, Resolved, *Other, false, 1));
            EXPECT_TRUE(SetupMeshDrawCommands(DomainGraph, Prepared, Resolved, *Submission, false, 1));

            FResolvedStaticMeshView MissingOwner;
            MissingOwner.GPUScenePrimitives.Records = Resolved.GPUScenePrimitives.Records;
            EXPECT_FALSE(SetupMeshDrawCommands(DomainGraph, Prepared, MissingOwner, *Submission, false, 1));
            MissingOwner.GPUScenePrimitives.Records.front() = {};
            EXPECT_FALSE(MissingOwner.GPUScenePrimitives.MatchesSubmission(*Submission));
            EXPECT_TRUE(FGPUScenePrimitiveCollector{}.MatchesSubmission(*Submission));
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

	TEST_F(FGPUSceneTests, DynamicInstancingMatchesEffectiveStateAndPreservesOrderedRuns)
	{
		using namespace RendererPrivate;
		class FDeclaration final : public FRHIVertexDeclaration
		{
		public:
			FVertexDeclarationElementList Elements;
			auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
		};
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			auto& Commands = Executor.GetImmediateCommandList();
			FGraphicsMinimalPipelineStateInitializer AInitializer; AInitializer.VertexDeclaration = new FDeclaration;
			auto A = FMeshPassShaderBindings(EMeshPipelinePass::Forward, AInitializer);
			auto BInitializer = AInitializer; BInitializer.VertexDeclaration = new FDeclaration;
			auto B = FMeshPassShaderBindings(EMeshPipelinePass::Forward, BInitializer);
			FMeshDrawCommand First; First.CachedPipelineId = A.GetPipelineId(); First.bFinalized = true;
			First.DrawParameters = FRHIDrawIndexedArguments{3, 1, 2, -3, 17};
			First.VertexStreams.push_back({0, nullptr, 12, 32});
			auto Second = First; Second.CachedPipelineId = B.GetPipelineId();
			std::get<FRHIDrawIndexedArguments>(Second.DrawParameters).FirstInstance = 23;
			EXPECT_TRUE(First.MatchesForDynamicInstancing(Second));
			EXPECT_EQ(First.GetDynamicInstancingHash(), Second.GetDynamicInstancingHash());
			auto Different = Second; Different.VertexStreams[0].Offset++;
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			Different = Second; Different.DepthBias[0] = 1.f;
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			Different = Second; Different.FragmentBindings.Parameters.push_back({.BindingIndex = 2, .Offset = 16});
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Different));
			BInitializer = AInitializer;
			auto Raster = AInitializer.RasterizerState->GetInitializer();
			Raster.FrontFace = Raster.FrontFace == ERHIFrontFace::Clockwise ? ERHIFrontFace::CounterClockwise : ERHIFrontFace::Clockwise;
			BInitializer.RasterizerState = RHICreateRasterizerState(Raster);
			B = FMeshPassShaderBindings(EMeshPipelinePass::Forward, BInitializer); Second.CachedPipelineId = B.GetPipelineId();
			EXPECT_FALSE(First.MatchesForDynamicInstancing(Second));
			Second.CachedPipelineId = A.GetPipelineId();

			FPreparedStaticMeshView Prepared;
			FResolvedStaticMeshView Resolved;
			auto Binding = std::make_shared<FStaticMeshBatchBinding>(); Binding->Declaration = A.GetState().VertexDeclaration;
			FGPUSceneDynamicContext Submission;
			Resolved.GPUScenePrimitives.Context = &Submission;
			for (uint32 Index = 0; Index < 5; ++Index)
			{
				FPreparedStaticMeshPrimitive Primitive; Primitive.CollectedBinding = Binding;
				Primitive.LocalToWorld = Math::TranslationMatrix(FVector3(Index, 0.0, 0.0));
				Prepared.Primitives.push_back(Primitive);
				auto Description = std::make_shared<FMeshDrawDescription>(); Description->Geometry.InstanceCount = 1;
				FPreparedStaticMeshDraw Draw; Draw.Command = Description; Draw.PrimitiveIndex = Index; Draw.ResolvedIndex = Index;
				if (Index == 4) Prepared.Translucent.push_back(Draw); else Prepared.Opaque.push_back(Draw);
				Resolved.GPUScenePrimitives.Records.push_back({Index, 2 * Index});
				auto Command = Index == 1 ? Second : First;
				if (Index == 2) Command.DepthBias[0] = 1.f;
				auto& Record = Resolved.Draws.emplace_back(); Record.bReady = true;
				AddTestMeshDrawCommand(Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::Forward), Command, Index);
			}
			FRDGBuilder SetupGraph;
			ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Prepared, Resolved, *Resolved.GPUScenePrimitives.Context, true, 5));
			EXPECT_EQ(Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::Forward).GetMeshDrawCommands().size(), 4u);
			const auto* Leader = Resolved.GetVisibleMeshDrawCommand(Prepared.Opaque[0], EMeshPipelinePass::Forward);
			const auto* Follower = Resolved.GetVisibleMeshDrawCommand(Prepared.Opaque[1], EMeshPipelinePass::Forward);
			ASSERT_TRUE(Leader && Follower);
			EXPECT_EQ(Leader->NumInstances, 2u); EXPECT_EQ(Leader, Follower);
			EXPECT_EQ(Leader->InstanceIdStream, FInstanceCullingDrawParams::Direct);
			EXPECT_EQ(Leader->SourceDrawIndex, 0u);
			EXPECT_TRUE(Resolved.GetVisibleMeshDrawCommand(Prepared.Opaque[2], EMeshPipelinePass::Forward));
			EXPECT_TRUE(Resolved.GetVisibleMeshDrawCommand(Prepared.Opaque[3], EMeshPipelinePass::Forward));
			EXPECT_TRUE(Resolved.GetVisibleMeshDrawCommand(Prepared.Translucent[0], EMeshPipelinePass::Forward));
			FBufferRHIRef Extracted;
			SetupGraph.QueueBufferExtraction(Resolved.DirectInstanceIds, &Extracted, ERHIAccess::GraphicsShaderRead);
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

    TEST_F(FGPUSceneTests, PassCompactionUsesAdmittedSourcesAndPreservesInstanceIds)
    {
        using namespace RendererPrivate;
        class FDeclaration final : public FRHIVertexDeclaration
        {
            FVertexDeclarationElementList Elements;
            auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
        };
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            auto& Commands = Executor.GetImmediateCommandList();
            FMeshPassShaderBindings Pipeline(EMeshPipelinePass::Forward, {.VertexDeclaration = new FDeclaration});
            FMeshDrawCommand Command; Command.CachedPipelineId = Pipeline.GetPipelineId(); Command.bFinalized = true;
            Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
            FPreparedStaticMeshView Prepared; FResolvedStaticMeshView Resolved;
            auto Binding = std::make_shared<FStaticMeshBatchBinding>(); Binding->Declaration = Pipeline.GetState().VertexDeclaration;
            auto Submission = std::make_shared<FGPUSceneDynamicContext>();
            Resolved.GPUScenePrimitives.Context = Submission.get();
            for (uint32 Index = 0; Index < 6; ++Index)
            {
                FPreparedStaticMeshPrimitive Primitive; Primitive.CollectedBinding = Binding;
                Prepared.Primitives.push_back(Primitive);
                auto Description = std::make_shared<FMeshDrawDescription>(); Description->Geometry.InstanceCount = 1;
                Prepared.Opaque.push_back({.Command = Description, .ResolvedIndex = Index, .PrimitiveIndex = Index});
                Resolved.Draws.emplace_back().bReady = Index != 1;
                Resolved.GPUScenePrimitives.Records.push_back({Index, Index});
                AddTestMeshDrawCommand(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()), Command, Index);
            }
            // Final admission removes a source without renumbering ResolvedIndex.
            Prepared.Opaque.erase(Prepared.Opaque.begin() + 1);
            FRDGBuilder SetupGraph;
            ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Prepared, Resolved, *Submission, true, 6));
            const auto& Pass = Resolved.GetMeshDrawCommandPass(Pipeline.GetPass());
            ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 2u);
            EXPECT_EQ(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()).GetVisibleForSource(0), &Pass.GetMeshDrawCommands()[0]);
            EXPECT_FALSE(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()).GetVisibleForSource(1));
            for (uint32 Source = 2; Source < 6; ++Source)
                EXPECT_EQ(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()).GetVisibleForSource(Source), &Pass.GetMeshDrawCommands()[1]);
            EXPECT_EQ(Pass.GetMeshDrawCommands()[0].SourceDrawIndex, 0u);
            const auto& Group = Pass.GetMeshDrawCommands()[1];
            EXPECT_EQ(Group.SourceDrawIndex, 2u); EXPECT_EQ(Group.NumInstances, 4u);
            EXPECT_EQ(Group.NumSourceDraws, 4u);
			FSceneUniformBuffer SceneUniforms;
			FInstanceCullingResources CullingResources;
			FInstanceCullingManager Manager(SetupGraph, SceneUniforms, CullingResources);
			auto Culling = Manager.CreateContext(Manager.RegisterView(FSceneView{}), Pipeline.GetPass());
			FInstanceCullingAdmissionDiagnostics Diagnostics;
			auto CullingCommands = FMeshCommandOneFrameArray(Pass.GetMeshDrawCommands().begin(), Pass.GetMeshDrawCommands().end());
            EXPECT_FALSE(Culling->SetupDrawCommands(CullingCommands, BuildMeshDrawCommandCullingPayloads(Prepared, Resolved),
                Submission.get(), &Diagnostics));
			EXPECT_EQ(Diagnostics.IncompatibleCandidates, 0u);
            const std::weak_ptr<FGPUSceneDynamicContext> OwnerLife = Submission;
            Resolved.GPUScenePrimitives = {};
            FBufferRHIRef Extracted;
            SetupGraph.QueueBufferExtraction(Resolved.DirectInstanceIds, &Extracted, ERHIAccess::GraphicsShaderRead);
            SetupGraph.Execute(Commands, &Allocator);
            ASSERT_TRUE(Submission->RegisterGraphUse(SetupGraph));
            Submission.reset();
            EXPECT_TRUE(OwnerLife.expired());
            ASSERT_TRUE(Extracted);
            Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
            const auto& Bytes = static_cast<FSceneBuffer*>(Extracted.GetReference())->Bytes;
            std::array<uint32, 4> Ids;
            ASSERT_GE(Bytes.size(), sizeof(Ids));
            std::memcpy(Ids.data(), Bytes.data(), sizeof(Ids));
            EXPECT_EQ(Ids, (std::array<uint32, 4>{2, 3, 4, 5}));
            const auto* Data = Pass.GetMeshDrawCommands().data();
            EXPECT_EQ(Resolved.GetMeshDrawCommandPass(Pipeline.GetPass()).GetMeshDrawCommands().data(), Data);
            const auto OldFrame = GRenderFrameCounterRenderThread;
            ++GRenderFrameCounterRenderThread;
            const auto Expired = Pass.Draw(Commands);
            EXPECT_FALSE(Expired.bComplete); EXPECT_EQ(Expired.NativeSubmissions, 0u);
            EXPECT_FALSE(Pass.GetVisibleForSource(0));
            GRenderFrameCounterRenderThread = OldFrame;
        });
        FlushRenderingCommands();
    }

	TEST_F(FGPUSceneTests, SharedCommandsRetainOnlyCanonicalPipelineAndInvalidateIndependently)
	{
		using namespace RendererPrivate;
		class FDeclaration final : public FRHIVertexDeclaration
		{
		public:
			auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
		private:
			FVertexDeclarationElementList Elements;
		};
		EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
			FGraphicsMinimalPipelineStateInitializer Initializer;
			FMeshPassShaders Shaders;
			Shaders.FactoryKey = FStaticMeshBatchBinding{}.GetFactoryKey();
			Initializer.VertexDeclaration = new FDeclaration;
			auto A = FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer, Shaders);
			Initializer.VertexDeclaration = new FDeclaration;
			auto B = FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer, Shaders);
			auto SourceA = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(1), std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene->Get());
			auto SourceB = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(1), std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene->Get());
			SourceA->AddStaticMeshes();
			SourceB->AddStaticMeshes();
			FCachedMeshDrawCommandStorage Cache;
			FPreparedStaticMeshDraw Draw{.Command = std::make_shared<FMeshDrawDescription>(), .StaticMeshIndex = 0};
			const FPreparedStaticMeshPrimitive PrimitiveA{.StaticMeshes = SourceA->GetStaticMeshes()};
			const FPreparedStaticMeshPrimitive PrimitiveB{.StaticMeshes = SourceB->GetStaticMeshes()};
			const auto KeyA = Cache.MakeKey(Draw, PrimitiveA, A);
			const auto KeyB = Cache.MakeKey(Draw, PrimitiveB, B);
			EXPECT_EQ(KeyA.Pipeline, KeyB.Pipeline);
			EXPECT_EQ(KeyA.Pipeline.PipelineId, A.GetPipelineId());
			// Mutating construction input cannot change a published pipeline or its cached key.
			Initializer.RasterizerState = RHICreateRasterizerState({.LineWidth = 3.f});
			EXPECT_NE(A.GetState().RasterizerState->GetInitializer().LineWidth, Initializer.RasterizerState->GetInitializer().LineWidth);
			EXPECT_EQ(KeyA.Pipeline, A.GetDrawKey());
			EXPECT_NE(KeyA.Pipeline.PipelineId, FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer).GetPipelineId());
			Initializer.RasterizerState = B.GetState().RasterizerState;
			Shaders.LayoutKey = FXxHash64{123};
			const FMeshPassShaderBindings OtherLayout(EMeshPipelinePass::Forward, Initializer, Shaders);
			EXPECT_EQ(A.GetPipelineId(), OtherLayout.GetPipelineId());
			EXPECT_NE(KeyA.Pipeline, OtherLayout.GetDrawKey());
			EXPECT_EQ(Cache.MakeKey(Draw, PrimitiveA, B).Pipeline, KeyB.Pipeline);
			auto MakeCommand = [](const FMeshPassShaderBindings& Pipeline) {
				FMeshDrawCommand Command; Command.CachedPipelineId = Pipeline.GetPipelineId();
				Command.bFinalized = true; Command.bCached = true;
				Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
				return Command;
			};
			// Dynamic instancing sees the same native declaration and bindings.
			// Static reuse must still return the layout selected for each source.
			EXPECT_TRUE(MakeCommand(A).MatchesForDynamicInstancing(MakeCommand(OtherLayout)));
			const auto First = Cache.Publish(KeyA, MakeCommand(A), *SourceA);
			EXPECT_FALSE(Cache.FindCachedCommand(Cache.MakeKey(Draw, PrimitiveA, OtherLayout), *SourceA));
			{
				auto SourceC = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(3),
					std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene->Get());
				SourceC->AddStaticMeshes();
				const auto OtherKey = Cache.MakeKey(Draw, {.StaticMeshes = SourceC->GetStaticMeshes()}, OtherLayout);
				const auto Other = Cache.Publish(OtherKey, MakeCommand(OtherLayout), *SourceC);
				ASSERT_TRUE(Other);
				ASSERT_NE(First.StateBucketId, INDEX_NONE);
				EXPECT_NE(First.StateBucketId, Other.StateBucketId);
				EXPECT_NE(Cache.GetCommand(First), Cache.GetCommand(Other));
				EXPECT_EQ(Cache.SelectStaticCommand(*SourceC, *OtherKey.Mesh.List, Draw.StaticMeshIndex,
					OtherKey.Pipeline.Selection.Pass).Command, Cache.GetCommand(Other));
				SourceC->RemoveCachedMeshDrawCommands();
				auto Multi = MakeCommand(OtherLayout);
				std::get<FRHIDrawIndexedArguments>(Multi.DrawParameters).InstanceCount = 2;
				const auto Direct = Cache.Publish(OtherKey, std::move(Multi), *SourceC);
				ASSERT_TRUE(Direct);
				EXPECT_EQ(Direct.StateBucketId, INDEX_NONE);
				ASSERT_TRUE(Cache.GetCommand(Direct));
				EXPECT_EQ(Cache.SelectStaticCommand(*SourceC, *OtherKey.Mesh.List, Draw.StaticMeshIndex,
					OtherKey.Pipeline.Selection.Pass).Command, Cache.GetCommand(Direct));
				const auto Reused = Cache.Publish(OtherKey, MakeCommand(OtherLayout), *SourceC);
				EXPECT_EQ(Reused.StateBucketId, Other.StateBucketId);
				EXPECT_EQ(Cache.FindCachedCommand(OtherKey, *SourceC), Reused);
				SourceC->RemoveCachedMeshDrawCommands();
			}
			const auto Second = Cache.Publish(KeyB, MakeCommand(B), *SourceB);
			const auto InfoA = Cache.FindCachedCommand(KeyA, *SourceA), InfoB = Cache.FindCachedCommand(KeyB, *SourceB);
			ASSERT_EQ(First, InfoA); ASSERT_EQ(Second, InfoB);
			ASSERT_NE(InfoA, InfoB); ASSERT_EQ(Cache.GetCommand(InfoA), Cache.GetCommand(InfoB));
			EXPECT_EQ(InfoA.StateBucketId, InfoB.StateBucketId);
			{
				FParallelMeshDrawCommandPass Frame(EMeshPipelinePass::Forward);
				Frame.AddCachedMeshDrawCommand(*Cache.GetCommand(InfoA), {});
				Frame.AddCachedMeshDrawCommand(*Cache.GetCommand(InfoB), {});
				auto InstanceA = Frame.GetMeshDrawCommands()[0], InstanceB = Frame.GetMeshDrawCommands()[1];
				EXPECT_TRUE(InstanceA.MatchesForDynamicInstancing(InstanceB));
				InstanceB.DepthBias[0] = 1.f;
				EXPECT_FALSE(InstanceA.MatchesForDynamicInstancing(InstanceB));
				InstanceB.DepthBias[0] = 0.f;
				{
					FCachedMeshDrawCommandStorage OtherScene;
					auto OtherSource = std::make_shared<FPrimitiveSceneInfo>(FPrimitiveComponentId(3),
						std::make_shared<FStaticCommandTestProxy>(nullptr, std::vector<FMaterialRenderProxy*>{}), FMatrix(1.0), Scene->Get());
					OtherSource->AddStaticMeshes();
					auto DifferentGeometry = MakeCommand(A);
					std::get<FRHIDrawIndexedArguments>(DifferentGeometry.DrawParameters).IndexCount = 6;
					const auto SceneKey = OtherScene.MakeKey(Draw, {.StaticMeshes = OtherSource->GetStaticMeshes()}, A);
					const auto OtherCommand = OtherScene.Publish(SceneKey, std::move(DifferentGeometry), *OtherSource);
					const auto OtherInfo = OtherScene.FindCachedCommand(SceneKey, *OtherSource);
					ASSERT_EQ(OtherCommand, OtherInfo);
					EXPECT_EQ(OtherInfo.StateBucketId, InfoA.StateBucketId);
					FParallelMeshDrawCommandPass OtherFrame(EMeshPipelinePass::Forward);
					OtherFrame.AddCachedMeshDrawCommand(*OtherScene.GetCommand(OtherInfo), {});
					auto OtherVisible = OtherFrame.GetMeshDrawCommands().back();
					EXPECT_FALSE(InstanceA.MatchesForDynamicInstancing(OtherVisible));
				}
			}
			A = {}; B = {};
			SourceA->RemoveCachedMeshDrawCommands();
			EXPECT_EQ(Cache.FindCachedCommand(KeyB, *SourceB), Second);
			EXPECT_FALSE(Cache.GetCommand(InfoA));
			ASSERT_TRUE(Cache.GetCommand(Second));
			EXPECT_EQ(Cache.GetCommand(Second)->CachedPipelineId, KeyB.Pipeline.PipelineId);
			// A new publication may reuse both indices. Resolve through the current binding key.
			auto Replacement = *Cache.GetCommand(Second);
			Replacement.DepthBias[0] = 1.f;
			auto ReplacementKey = KeyB; ++ReplacementKey.Bindings[1];
			const auto Rebuilt = Cache.Publish(ReplacementKey, Replacement, *SourceB);
			ASSERT_TRUE(Rebuilt);
			EXPECT_EQ(Rebuilt.StateBucketId, Second.StateBucketId);
			ASSERT_TRUE(Cache.GetCommand(Rebuilt));
			EXPECT_EQ(Cache.GetCommand(Rebuilt)->DepthBias, Replacement.DepthBias);
			EXPECT_EQ(Cache.Num(), 1u);
			EXPECT_FALSE(Cache.FindCachedCommand(KeyB, *SourceB)); EXPECT_EQ(Cache.FindCachedCommand(ReplacementKey, *SourceB), Rebuilt);
			SourceB->RemoveCachedMeshDrawCommands();
			EXPECT_EQ(Cache.Num(), 0u); EXPECT_FALSE(Cache.FindCachedCommand(ReplacementKey, *SourceB));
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
            class FDeclaration final : public FRHIVertexDeclaration {
                FVertexDeclarationElementList Elements;
                auto GetElements() const -> const FVertexDeclarationElementList& override { return Elements; }
            };
        EnqueueRenderCommand("GPUSceneTest", [&](FRHICommandListImmediate&) {
            FPreparedStaticMeshView Prepared;
            FResolvedStaticMeshView Resolved;
            auto Persistent = std::make_shared<FGPUSceneDynamicContext>((*Scene)->GPUScene);
            FPreparedStaticMeshView SnapshotView;
            AddGPUSceneDraw(SnapshotView, &Info()).InstanceSceneDataId = {1};
            Resolved.GPUScenePrimitives.Context = FGPUScenePrimitiveCollector::Collect(SnapshotView, *Persistent).Context;
            auto Binding = std::make_shared<FStaticMeshBatchBinding>();
            auto Pipeline = FMeshPassShaderBindings(EMeshPipelinePass::GBuffer,
                FGraphicsMinimalPipelineStateInitializer{.VertexDeclaration = new FDeclaration});
            auto IndexBuffer = MakeRefCount<FSceneBuffer>(FRHIBufferCreateDesc::Create("CullingIndices", 12, 4, EBufferUsageFlags::IndexBuffer));
            const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
            auto A = std::make_shared<FMeshDrawDescription>(); A->Geometry = {.bIndexed = true, .ElementCount = 3};
            auto B = std::make_shared<FMeshDrawDescription>(*A);
            for (uint32 Index = 0; Index < 128; ++Index)
            {
                FPreparedStaticMeshPrimitive Primitive; Primitive.CollectedBinding = Binding;
                Primitive.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
                Primitive.InstanceSceneDataId = {Index + 1};
                Primitive.PrimitiveIdMode = Index < 64 ? EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo : EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
                Prepared.Primitives.push_back(Primitive);
                Prepared.Opaque.push_back({.Command = Index < 64 ? A : B, .ResolvedIndex = Index, .PrimitiveIndex = Index});
                Resolved.GPUScenePrimitives.Records.push_back({Index, Index});
                FMeshDrawCommand Command; Command.CachedPipelineId = Pipeline.GetPipelineId(); Command.bFinalized = true;
                Command.IndexBuffer = IndexBuffer; Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 0, 0, 0};
                Command.DepthBias[0] = Index < 64 ? 0.f : 1.f;
                Command.FragmentBindings.Shader = Shader;
                auto& Record = Resolved.Draws.emplace_back(); Record.bReady = true;
                AddTestMeshDrawCommand(Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer), Command, Index);
            }
            FRDGBuilder SetupGraph;
            ASSERT_TRUE(Persistent->Upload(SetupGraph));
            ASSERT_TRUE(SetupMeshDrawCommands(SetupGraph, Prepared, Resolved, *Persistent, false, 128));
            FInstanceCullingResources CullingResources;
            FSceneView FirstView, SecondView;
            SecondView.ViewLocation = FVector3(1099511627776.0, 0.0, 0.0);
            auto MakeContext = [&](FRDGBuilder& Graph, const FSceneView& View) {
                auto& SceneUniforms = *Graph.AllocObject<FSceneUniformBuffer>();
                SceneUniforms.Set(*(*Scene)->GPUScene);
                auto& Manager = *Graph.AllocObject<FInstanceCullingManager>(Graph, SceneUniforms, CullingResources);
                auto Context = Manager.CreateContext(Manager.RegisterView(View), EMeshPipelinePass::GBuffer);
                auto Visible = Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::GBuffer).GetMeshDrawCommands();
                FMeshCommandOneFrameArray Commands(Visible.begin(), Visible.end());
                auto Sources = BuildMeshDrawCommandCullingPayloads(Prepared, Resolved);
                const auto SubmissionReferences = Persistent.use_count();
                EXPECT_TRUE(SceneUniforms.GetBuffer(Graph)->GPUSceneInstanceSceneData);
                const auto InstanceBuffer = Persistent->GetGPUScene().GetResourceBuffers()[1];
                const auto References = InstanceBuffer->GetRefCount();
                EXPECT_TRUE(Context->SetupDrawCommands(Commands, Sources, Persistent.get()));
                EXPECT_EQ(InstanceBuffer->GetRefCount(), References);
                EXPECT_EQ(Persistent.use_count(), SubmissionReferences);
                EXPECT_EQ(Context->GetCandidateCount(), 128u);
                EXPECT_EQ(Context->GetRuns().size(), 2u);
                EXPECT_EQ(Context->GetRuns()[0].FirstInstance, 0u);
                EXPECT_EQ(Context->GetRuns()[1].FirstInstance, 64u);
                EXPECT_EQ(Context->GetRuns()[1].GetFirstCandidate(), 64u);
                return Context;
            };
            FRDGBuilder Rejected; Rejected.Configure({.bEnableAsyncCompute = true});
            Rejected.BeginCapture();
            auto Second = MakeContext(Rejected, SecondView);
            FInstanceCullingTelemetry FirstTelemetry, SecondTelemetry;
            // Unprepared culling resources cannot dispatch, even if the graph is submitted.
            {
                FRDGBuilder Abandoned;
                auto First = MakeContext(Abandoned, FirstView);
                First->BuildRenderingCommands(FirstTelemetry, true, false);
                EXPECT_FALSE(First->IsCullingDispatched());
            }
            EXPECT_FALSE(Second->IsCullingDispatched());
            EXPECT_EQ(FirstTelemetry.GPUCullingBufferBytes, 128u * sizeof(uint32) + 2u * (sizeof(FInstanceCullingRun) + 16u + sizeof(FRHIDrawIndexedIndirectArguments)));
            EXPECT_GT(FirstTelemetry.GPUCullingSceneCapacityBytes, 0u);
            EXPECT_EQ(FirstTelemetry.GPUCullingStandaloneSceneCapacityBytes, 0u);
            RHI.EnableIndependentComputeForCompilation();
            {
                const auto Params = Second->BuildRenderingCommands(SecondTelemetry, true, false);
                auto Reads = Rejected.AllocParameters<FInstanceCullingDrawParams>();
                Reads->InstanceIds = Params.InstanceIds;
                Reads->DrawIndirectArgsBuffer = Params.DrawIndirectArgsBuffer;
                Rejected.AddPass("Culling.Consumer", ERDGPassType::Graphics, Reads,
                    [](FRHICommandListImmediate&, const FInstanceCullingDrawParams&) {});
                ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Rejected));
                EXPECT_TRUE(Rejected.HasCompiledPlan());
                EXPECT_FALSE(Rejected.GetGPUCompletion()); EXPECT_FALSE(Second->IsCullingDispatched());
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
                auto CompileRejected = MakeContext(Graph, FirstView);
                CompileRejected->BuildRenderingCommands(Telemetry, false, false);
                FRDGBudget Budget; Budget.MaxPasses = 0; Graph.Configure({.Budget = Budget});
                EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
                EXPECT_FALSE(Graph.GetGPUCompletion()); EXPECT_FALSE(CompileRejected->IsCullingDispatched());
            }
            FInstanceCullingTelemetry RetryTelemetry;
            {
                FRDGBuilder Graph;
                auto Retry = MakeContext(Graph, FirstView);
                Retry->BuildRenderingCommands(RetryTelemetry, false, false);
                Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);

                Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
                EXPECT_TRUE(Graph.GetGPUCompletion());
                EXPECT_FALSE(Retry->IsCullingDispatched());
                EXPECT_EQ(RetryTelemetry.GPUCullingDispatchFailureViews, 1u);
                EXPECT_EQ(Retry->GetArgumentIndex(0), FInstanceCullingContext::InvalidArgument);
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
			(*Scene)->UpdatePrimitiveInstances(Id, std::vector{Update});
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
			Reads->InstanceIds[Reads->Direct] = Drawing.CreateUniformBuffer(FInstanceIdShaderParameters{Drawing.CreateSRV(Handle, 0, Buffer->GetSize())});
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
			FPreparedStaticMeshView Prepared;
			FPreparedStaticMeshPrimitive Primitive; Primitive.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
			Primitive.GPUSceneInstanceCount = 1;
			Primitive.PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData; Prepared.Primitives.push_back(Primitive);
			auto Description = std::make_shared<FMeshDrawDescription>(); Description->PipelineKey.FactoryKey = FStaticMeshBatchBinding{}.GetFactoryKey();
			Prepared.Opaque.push_back({.Command = Description});
			Lifetime = (*Scene)->GPUScene;
			Submission = std::make_unique<FGPUSceneDynamicContext>((*Scene)->GPUScene);
			const auto Data = PrepareStaticGPUScene(Prepared, *Submission);
			ASSERT_EQ(Data.Records.size(), 1u); ASSERT_TRUE(Data.Context); EXPECT_TRUE(Data.Context->IsUsingPersistentGPUScene());
			EXPECT_EQ(&Data.Context->GetGPUScene(), (*Scene)->GPUScene.get());
			EXPECT_NE(Data.Records[0].InstanceId, Info().InstanceSceneDataOffset);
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
