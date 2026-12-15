#include "Tasks/Task.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIDynamicBufferPagePool.h"
#include <gtest/gtest.h>
#include "Backend/RHIValidation.h"
#include "Backend/RHICreation.h"

#include "RHI.h"
#include "RHIContext.h"
#include "DynamicRHI.h"
#include "Backend/RHIShaderParameterValidationInternal.h"
#include "RHIBufferUploadData.h"
#include "RHIThread.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"

namespace Durin
{
	namespace
	{
		template<class T>
		concept CDrawContext = requires(T& Context, const FRHIDrawArguments& Args) { Context.RHIDraw(Args); };

		static_assert(std::derived_from<IRHICommandContext, IRHIComputeContext>);
		static_assert(requires(IRHIComputeContext& Context) { Context.RHIDispatch(1, 1, 1); });
		static_assert(CDrawContext<IRHICommandContext> && !CDrawContext<IRHIComputeContext>);

		template<class T>
		concept CDispatchList = requires(T& List) { List.Dispatch(1, 1, 1); };

		template<class T>
		concept CDrawList = requires(T& List, const FRHIDrawArguments& Args) { List.Draw(Args); };

		template<class T>
		concept CRenderPassList = requires(T& List, const FRHIRenderPassInfo& Pass) { List.BeginRenderPass(Pass, FName{}); };

		static_assert(std::derived_from<FRHIComputeCommandList, FRHICommandListBase>);
		static_assert(std::derived_from<FRHICommandList, FRHIComputeCommandList>);
		static_assert(!CDispatchList<FRHICommandListBase> && CDispatchList<FRHIComputeCommandList>);
		static_assert(!CDrawList<FRHIComputeCommandList> && CDrawList<FRHICommandList>);
		static_assert(!CRenderPassList<FRHIComputeCommandList> && CRenderPassList<FRHICommandList>);

		auto MakeByteVector(std::initializer_list<uint8> Values) -> Durin::FByteBuffer
		{
			Durin::FByteBuffer Result;
			Result.reserve(Values.size());
			for (uint8 Value : Values) Result.push_back(static_cast<std::byte>(Value));
			return Result;
		}

		struct FCountedDelete
		{
			void operator()(int* Value) const
			{
				delete Value;
				++*Count;
			}

			int* Count = nullptr;
		};

		class FTrackedRHIResource final : public FRHIResource
		{
		public:
			explicit FTrackedRHIResource(bool& InDestroyed)
				: FRHIResource(ERHIResourceType::Buffer)
				, Destroyed(InDestroyed)
			{
			}

			~FTrackedRHIResource() override
			{
				Destroyed = true;
			}

		private:
			bool& Destroyed;
		};

		class FTestBuffer final : public FRHIBuffer
		{
		public:
			explicit FTestBuffer(uint32 Size)
				: FRHIBuffer(FRHIBufferCreateDesc::Create(
					"TestBuffer", Size, 1, EBufferUsageFlags::VertexBuffer))
			{
			}
			FTestBuffer(uint32 Size, EBufferUsageFlags Usage)
				: FRHIBuffer(FRHIBufferCreateDesc::Create(
					"TestBuffer", Size, 0, Usage))
			{
			}
			FTestBuffer(const FRHIBufferDesc& Desc)
				: FRHIBuffer(FRHIBufferCreateDesc::Create("TestBuffer", Desc)), Contents(Desc.Size) {}
			FByteBuffer Contents;

		};

		class FTestMappedWrite final : public FRHIBufferMappedWrite
		{
		public:
			FTestMappedWrite(std::shared_ptr<FRHIDynamicBufferWriteRange> InRange, uint32 InOffset)
				: Range(std::move(InRange)), Offset(InOffset) {}
			auto GetData() const -> void* override
			{ return static_cast<std::byte*>(Range->GetData()) + Offset; }
			auto Commit(IRHICommandContext& Context, FRHIBuffer* Buffer, uint32 WriteOffset, uint32 Size) -> void override
			{
				Context.RHIWriteBuffer(Buffer, WriteOffset, FByteView(static_cast<std::byte*>(GetData()), Size));
			}
		private:
			std::shared_ptr<FRHIDynamicBufferWriteRange> Range;
			uint32 Offset;
		};

		class FTestMappedBuffer final : public FRHIBuffer
		{
		public:
			FTestMappedBuffer()
				: FRHIBuffer(FRHIBufferCreateDesc::Create("MappedTest", 8, 0,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard))
			{
				require(Pool.AddPage(Memory, Memory->data(), 8));
			}
			auto TryAcquireMappedWrite(uint32 Offset, uint32) -> std::shared_ptr<FRHIBufferMappedWrite> override
			{
				++AcquireCount;
				if (auto Range = Pool.TryAcquire(8, 1))
					return std::make_shared<FTestMappedWrite>(std::move(Range), Offset);
				return {};
			}
			auto PrepareDiscardWrite(IRHICommandContext&) -> void override { ++FallbackDiscardCount; }
			std::shared_ptr<std::array<std::byte, 8>> Memory = std::make_shared<std::array<std::byte, 8>>();
			FRHIDynamicBufferPagePool Pool{1, 8};
			uint32 AcquireCount = 0;
			uint32 FallbackDiscardCount = 0;
		};

		class FTestShader final : public FRHIShader
		{
		public:
			explicit FTestShader(const FRHIShaderCreateDesc& Desc) : FRHIShader(Desc) {}
			FTestShader(EShaderFrequency Frequency, uint64 Hash,
				FShaderTargetIdentity Target = VulkanShaderTarget)
				: FRHIShader([&] {
					FRHIShaderDesc Desc(Frequency, FXxHash128{Hash, 0});
					Desc.Target = Target;
					Desc.CodeFormat = Target.OutputFormat;
					if (Frequency == EShaderFrequency::Compute) Desc.ComputeThreadGroupSize = {1, 1, 1};
					return Desc;
				}())
			{
			}
		};

		class FTestGPUTimingQuery final : public FRHIGPUTimingQuery
		{
		public:
			using FRHIGPUTimingQuery::PublishInvalid;
			~FTestGPUTimingQuery() override = default;
		};

		class FIndirectTestRHI : public FDynamicRHI
		{
		public:
			explicit FIndirectTestRHI(bool bSupported = true)
			{
				FRHICapabilities Capabilities;
				Capabilities.SupportedTextureDimensions =
					ERHITextureDimensionFlags::Texture2D
					| ERHITextureDimensionFlags::TextureCube;
				Capabilities.MaxTextureDimension2D = 4096;
				Capabilities.MaxTextureDimensionCube = 4096;
				Capabilities.MaxTextureArrayLayers = 256;
				Capabilities.MaxColorAttachments = 8;
				Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.bSupportsIndirectDraw = bSupported;
				Capabilities.bSupportsIndirectDispatch = bSupported;
				Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
				PublishCapabilities(Capabilities);
			}
			~FIndirectTestRHI() override { ClearCapabilities(); }
			auto Init(const FRHIInitializationContext&) -> void override {}
			auto Shutdown() -> void override { ClearCapabilities(); }
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
			auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override { return {}; }
			auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> FComputePipelineStateRHIRef override { return {}; }
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
			auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> FVertexDeclarationRHIRef override { return {}; }
			auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
			{ return {}; }
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> FSamplerRHIRef override { return {}; }
			auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
			{ return {}; }
		};

		class FPipelineCacheTestRHI : public FIndirectTestRHI
		{
		public:
			FPipelineCacheTestRHI() { InitializePipelineStateCache(*RHIGetCapabilities(), CreatePipelineCompileBackend()); }
			FPipelineCacheTestRHI(const FRHICapabilities& Caps, FRHIPipelineCompileBackend Backend)
			{
				InitializePipelineStateCache(Caps, std::move(Backend));
			}
			std::atomic<uint32> GraphicsCreations = 0, ComputeCreations = 0;
			std::function<void()> BeforeCreate;
			bool FailCompilation = false;
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override
			{ ++GraphicsCreations; return FailCompilation ? nullptr : MakeRefCount<FRHIGraphicsPipelineState>(); }
			auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> FComputePipelineStateRHIRef override
			{ ++ComputeCreations; return FailCompilation ? nullptr : MakeRefCount<FRHIComputePipelineState>(); }
		protected:
			auto CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend
			{
				return {
					.FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
					.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
					.CreateGraphics = [this](const auto&, const auto&) {
						if (BeforeCreate) BeforeCreate();
						return RHICreateGraphicsPipelineState({}, {}); },
					.CreateCompute = [this](const auto&, const auto&) {
						if (BeforeCreate) BeforeCreate();
						return RHICreateComputePipelineState({}, {}); },
				};
			}
		};

		class FScopedDynamicRHI final
		{
		public:
			explicit FScopedDynamicRHI(FDynamicRHI& RHI) : Previous(GDynamicRHI)
			{ GDynamicRHI = &RHI; }
			~FScopedDynamicRHI() { GDynamicRHI = Previous; }
		private:
			FDynamicRHI* Previous = nullptr;
		};

		class FTestVertexDeclaration final : public FRHIVertexDeclaration
		{
		public:
			FTestVertexDeclaration()
			{
				Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
			}
			explicit FTestVertexDeclaration(FVertexDeclarationElementList InElements)
				: Elements(std::move(InElements))
			{
			}

			auto GetElements() const -> const FVertexDeclarationElementList& override
			{
				return Elements;
			}

		private:
			FVertexDeclarationElementList Elements{};
		};

		class FRecordingCommandContext : public IRHICommandContext
		{
		public:
			bool bCaptureTextureReadbacks = false;
			std::vector<std::shared_ptr<RHIPrivate::FReadbackState>> TextureReadbacks;
			auto RHIEnqueueTextureReadback(FRHITexture*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
			{ if (bCaptureTextureReadbacks) TextureReadbacks.push_back(std::move(Request)); else Request->Fail(); }
			bool bCaptureBufferReadbacks = false;
			std::vector<std::shared_ptr<RHIPrivate::FReadbackState>> BufferReadbacks;
			std::function<void(RHIPrivate::FReadbackState&)> OnWaitForBufferReadback;
			auto RHIEnqueueBufferReadback(FRHIBuffer*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
			{ if (bCaptureBufferReadbacks) BufferReadbacks.push_back(std::move(Request)); else Request->Fail(); }
			auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override
			{
				if (OnWaitForBufferReadback) OnWaitForBufferReadback(Request);
			}

			IRHICommandContext* SecondaryQueue = nullptr;
			bool bStorageAttached = false;
			std::vector<FRHIGPUSyncPointRef> SubmissionWaits;
			auto RHIGetQueueContext(FRHIQueueId Queue) -> IRHICommandContext* override
			{ return Queue.Index == 1 ? SecondaryQueue : this; }
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
			{
				EXPECT_TRUE(bStorageAttached);
				SubmissionWaits = Desc.Waits;
				Operations.emplace_back("BeginSubmission");
			}
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override
			{ Operations.emplace_back("EndSubmission"); }
			auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
			{ Operations.emplace_back("ReleaseQueueOwnership"); }
			auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
			{ Operations.emplace_back("AcquireQueueOwnership"); }
			bool bRetainGPUStorage = false;
			std::vector<std::shared_ptr<void>> GPUStorage;
			auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
			{
				bStorageAttached = bool(Owner);
				if (bRetainGPUStorage && Owner) GPUStorage.push_back(std::move(Owner));
			}
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
			{
				Operations.emplace_back("BeginFrame");
				ObservedBeginFrameNumber = Args.FrameNumber;
			}
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
			auto RHISubmitCommandLists(std::unique_ptr<IRHIPlatformCommandBatch>) -> void override
			{
				Operations.emplace_back("SubmitToGPU");
				if (ResourceDestroyed)
				{
					ObservedResourceAliveAtSubmit = !*ResourceDestroyed;
				}
			}
			auto RHIEndFrame() -> void override
			{
				Operations.emplace_back("EndFrame");
				if (bFailEndFrame)
				{
					throw std::runtime_error("intentional EndFrame failure");
				}
				if (ResourceDestroyed)
				{
					ObservedResourceAliveAtEndFrame = !*ResourceDestroyed;
				}
			}
			auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
			{
				Operations.emplace_back("BeginRegion:" + std::string(Name));
			}
			auto RHIEndDiagnosticRegion() -> void override
			{
				Operations.emplace_back("EndRegion");
			}
			auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
			{
				Operations.emplace_back("BeginTiming");
				ObservedTimingQuery = Query;
			}
			auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
			{
				Operations.emplace_back("EndTiming");
				ObservedTimingQuery = Query;
			}
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
			{
				Operations.emplace_back("BeginRenderPass");
				ObservedColorTarget = Info.ColorRenderTargets[0];
				bHadExplicitColorView = Info.ColorRenderTargetViews[0] != nullptr;
				std::copy_n(
					Info.ColorClearValues[0].ClearValue.Color,
					4,
					ObservedClearValue.begin());
			}
			auto RHIEndRenderPass() -> void override { Operations.emplace_back("EndRenderPass"); }
			auto RHIBeginDrawingViewport(FRHIViewport*, FRHITexture*) -> void override
			{
				Operations.emplace_back("BeginDrawingViewport");
			}
			auto RHIEndDrawingViewport(
				FRHIViewport*, bool bPresent, bool bLockToVsync) -> void override
			{
				Operations.emplace_back("EndDrawingViewport");
				ObservedPresent = bPresent;
				ObservedLockToVsync = bLockToVsync;
			}
			auto RHISetViewport(float MinX, float, float, float, float, float) -> void override
			{
				Operations.emplace_back("Viewport" + std::to_string(static_cast<int>(MinX)));
			}
			auto RHISetScissor(float MinX, float, float, float) -> void override
			{
				Operations.emplace_back("Scissor" + std::to_string(static_cast<int>(MinX)));
			}
			auto RHISetDepthBias(float ConstantFactor, float, float) -> void override
			{
				Operations.emplace_back("DepthBias"
					+ std::to_string(static_cast<int>(ConstantFactor)));
			}
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override
			{
				Operations.emplace_back("PipelineState");
			}
			auto RHISetComputePipelineState(FRHIComputePipelineState&) -> void override
			{
				Operations.emplace_back("ComputePipelineState");
			}
			auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
			{
				Operations.emplace_back("VertexBuffer");
			}
			auto RHIBindIndexBuffer(FRHIBuffer*, uint32) -> void override
			{
				Operations.emplace_back("IndexBuffer");
			}
			auto RHITransitionBuffers(
				std::span<const FRHIBufferTransition> Transitions) -> void override
			{
				Operations.emplace_back("TransitionBuffers");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedBufferTransitions.assign(Transitions.begin(), Transitions.end());
			}
			auto RHITransitionTextures(
				std::span<const FRHITextureTransition> Transitions) -> void override
			{
				Operations.emplace_back("TransitionTextures");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedTextureTransitions.assign(Transitions.begin(), Transitions.end());
			}
			auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void override
			{ Operations.emplace_back("BeginTransition"); }
			auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
			{
				Operations.emplace_back("EndTransition");
				IRHICommandContext::RHIEndTransition(Transition);
			}
			auto RHICopyBuffer(FRHIBuffer*, FRHIBuffer*,
				std::span<const FRHIBufferCopyRegion> Regions) -> void override
			{
				Operations.emplace_back("CopyBuffer");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedBufferCopyRegions.assign(Regions.begin(), Regions.end());
			}
			auto RHICopyBufferToTexture(FRHIBuffer*, FRHITexture*,
				std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{
				Operations.emplace_back("CopyBufferToTexture");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedBufferTextureCopyRegions.assign(Regions.begin(), Regions.end());
			}
			auto RHICopyTextureToBuffer(FRHITexture*, FRHIBuffer*,
				std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{
				Operations.emplace_back("CopyTextureToBuffer");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedBufferTextureCopyRegions.assign(Regions.begin(), Regions.end());
			}
			auto RHICopyTexture(FRHITexture*, FRHITexture*,
				std::span<const FRHITextureCopyRegion> Regions) -> void override
			{
				Operations.emplace_back("CopyTexture");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				ObservedTextureCopyRegions.assign(Regions.begin(), Regions.end());
			}
			auto RHIWriteBuffer(
				FRHIBuffer* Buffer,
				uint32 Offset,
				Durin::FByteView Data) -> void override
			{
				Operations.emplace_back("WriteBuffer");
				ObservedBufferDataAddress = reinterpret_cast<uintptr_t>(Data.data());
				ObservedBuffer = Buffer;
				ObservedBufferOffset = Offset;
				ObservedBufferData.assign(Data.begin(), Data.end());
				if (auto* Test = dynamic_cast<FTestBuffer*>(Buffer); Test && !Test->Contents.empty())
					std::memcpy(Test->Contents.data() + Offset, Data.data(), Data.size());
			}
			auto RHIInitializeTexture(FRHITexture*) -> void override
			{
				Operations.emplace_back("InitializeTexture");
			}
			auto RHIUpdateTexture2D(
				FRHITexture*, uint32, uint32,
				const FUpdateTextureRegion2D&, uint32,
				Durin::FByteView SourceData) -> void override
			{
				Operations.emplace_back("UpdateTexture2D");
				ObservedTextureDataAddress = reinterpret_cast<uintptr_t>(SourceData.data());
				ObservedTextureData.assign(SourceData.begin(), SourceData.end());
			}
			auto RHIUpdateTexture3D(
				FRHITexture*, uint32,
				const FUpdateTextureRegion3D&, uint32, uint32,
				Durin::FByteView SourceData) -> void override
			{
				Operations.emplace_back("UpdateTexture3D");
				ObservedTextureDataAddress = reinterpret_cast<uintptr_t>(SourceData.data());
				ObservedTextureData.assign(SourceData.begin(), SourceData.end());
			}
			auto RHIReadTexture2D(
				FRHITexture*, uint32, uint32,
				Durin::FByteBuffer& OutData) -> bool override
			{
				Operations.emplace_back("ReadTexture2D");
				OperationThreadRoles.emplace_back(IsInRHIThread());
				OutData = MakeByteVector({7, 8, 9});
				return true;
			}

			auto RHIBlockUntilGPUIdle() -> void override
			{
				Operations.emplace_back("BlockUntilGPUIdle");
				OperationThreadRoles.emplace_back(IsInRHIThread());
			}
			auto RHIPushConstants(EShaderStageFlags, uint32, uint32 Size, const void* Data) -> void override
			{
				Operations.emplace_back("PushConstants");
				const auto* Bytes = static_cast<const std::byte*>(Data);
				ObservedPushConstants.assign(Bytes, Bytes + Size);
			}
			auto RHISetShaderParameters(
				FRHIShader* InShader,
				const std::span<const FRHIShaderParameterResource>& InParameters) -> void override
			{
				Operations.emplace_back("ShaderParameters");
				ObservedShader = InShader;
				ObservedShaderParameters.assign(InParameters.begin(), InParameters.end());
			}
			auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
			{
				Operations.emplace_back("Draw" + std::to_string(Arguments.VertexCount));
				ObservedDrawArguments = Arguments;
			}
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
			{
				Operations.emplace_back("Draw" + std::to_string(Arguments.IndexCount));
				ObservedDrawIndexedArguments = Arguments;
			}
			auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
			{
				Operations.emplace_back("Dispatch");
				ObservedDispatch = {X, Y, Z};
			}
			auto RHIDrawIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
			{
				Operations.emplace_back("DrawIndirect");
				ObservedIndirectBuffer = Buffer;
				ObservedIndirectOffset = Offset;
			}
			auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
			{
				Operations.emplace_back("DrawIndexedIndirect");
				ObservedIndirectBuffer = Buffer;
				ObservedIndirectOffset = Offset;
			}
			auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
			{
				Operations.emplace_back("DispatchIndirect");
				ObservedIndirectBuffer = Buffer;
				ObservedIndirectOffset = Offset;
			}

			std::vector<std::string> Operations;
			FRHIGPUTimingQuery* ObservedTimingQuery = nullptr;
			std::optional<uint64> ObservedBeginFrameNumber;
			std::vector<bool> OperationThreadRoles;
			FRHITexture* ObservedColorTarget = nullptr;
			bool bHadExplicitColorView = false;
			std::array<float, 4> ObservedClearValue{};
			Durin::FByteBuffer ObservedPushConstants;
			FRHIShader* ObservedShader = nullptr;
			std::vector<FRHIShaderParameterResource> ObservedShaderParameters;
			std::optional<FRHIDrawArguments> ObservedDrawArguments;
			std::optional<FRHIDrawIndexedArguments> ObservedDrawIndexedArguments;
			std::optional<std::array<uint32, 3>> ObservedDispatch;
			FRHIBuffer* ObservedIndirectBuffer = nullptr;
			uint64 ObservedIndirectOffset = 0;
			FRHIBuffer* ObservedBuffer = nullptr;
			uint32 ObservedBufferOffset = 0;
			Durin::FByteBuffer ObservedBufferData;
			uintptr_t ObservedBufferDataAddress = 0;
			Durin::FByteBuffer ObservedTextureData;
			uintptr_t ObservedTextureDataAddress = 0;
			std::vector<FRHIBufferTransition> ObservedBufferTransitions;
			std::vector<FRHITextureTransition> ObservedTextureTransitions;
			std::vector<FRHIBufferCopyRegion> ObservedBufferCopyRegions;
			std::vector<FRHIBufferTextureCopyRegion> ObservedBufferTextureCopyRegions;
			std::vector<FRHITextureCopyRegion> ObservedTextureCopyRegions;
			bool* ResourceDestroyed = nullptr;
			bool ObservedResourceAliveAtSubmit = false;
			bool ObservedResourceAliveAtEndFrame = false;
			bool ObservedPresent = false;
			bool ObservedLockToVsync = false;
			bool bFailEndFrame = false;
		};
	}

	TEST(FRHICommandListTests, SampledViewCacheRetriesAfterAllocationFailure)
	{
		class FRetryViewRHI final : public FIndirectTestRHI
		{
		public:
			uint32 Attempts = 0;
			auto RHICreateTextureView(FRHITexture* Texture, const FRHITextureViewDesc& Desc) noexcept
				-> FTextureViewRHIRef override
			{
				if (++Attempts == 1) return {};
				return MakeRefCount<FRHITextureView>(Texture, Desc);
			}
		} RHI;
		FScopedDynamicRHI Active(RHI);
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Input", 8, 8,
			EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::ShaderResource));
		const auto Desc = MakeDefaultTextureViewDesc(*Texture, ERHITextureViewUsage::Sampled);
		FRHITextureViewCache Cache;
		EXPECT_FALSE(Cache.GetOrCreate(Texture, Desc));
		const auto Recovered = Cache.GetOrCreate(Texture, Desc);
		ASSERT_TRUE(Recovered);
		EXPECT_EQ(Cache.GetOrCreate(Texture, Desc), Recovered);
		EXPECT_EQ(RHI.Attempts, 2u);
	}

	TEST(FRHICommandListTests, SubmissionQueuesShareGPUResourcesWithoutRetainingCPUCommands)
	{
		for (bool bThreaded : {false, true})
		{
			FRecordingCommandContext Primary, Secondary;
			Primary.SecondaryQueue = &Secondary;
			Primary.bRetainGPUStorage = Secondary.bRetainGPUStorage = true;
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Primary);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginGPUSubmission({.Queue = {1}});
			auto Buffer = MakeRefCount<FTestBuffer>(16);
			Commands.BindVertexBuffer(0, Buffer, 0);
			auto Capture = std::make_shared<int>(7);
			std::weak_ptr<int> CPU = Capture;
			Commands.EnqueueLambda([Capture] { EXPECT_EQ(*Capture, 7); }, sizeof(int));
			Capture.reset();
			Commands.SetViewport(1, 0, 0, 16, 16, 1);
			Commands.BeginDiagnosticRegion("Secondary");
			Commands.EndDiagnosticRegion();
			Commands.SwitchPipeline(ERHIPipeline::None);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetViewport(2, 0, 0, 16, 16, 1);
			Commands.EndGPUSubmission();
			Commands.SetViewport(3, 0, 0, 16, 16, 1);
			Executor.Submit({}, ERHISubmitFlags::SubmitToGPU);
			Executor.CreateFence().Wait();
			EXPECT_EQ(Secondary.Operations, (std::vector<std::string>{
				"BeginSubmission", "VertexBuffer", "Viewport1", "BeginRegion:Secondary", "EndRegion", "Viewport2", "EndSubmission"}));
			EXPECT_EQ(Primary.Operations, (std::vector<std::string>{"Viewport3", "SubmitToGPU"}));
			EXPECT_FALSE(Primary.bStorageAttached);
			EXPECT_FALSE(Secondary.bStorageAttached);
			ASSERT_EQ(Primary.GPUStorage.size(), 1u);
			ASSERT_EQ(Secondary.GPUStorage.size(), 1u);
			EXPECT_EQ(Primary.GPUStorage.front(), Secondary.GPUStorage.front());
			std::weak_ptr<void> Owner = Primary.GPUStorage.front();
			EXPECT_TRUE(CPU.expired());
			Primary.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			EXPECT_FALSE(Owner.expired());
			Secondary.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
			EXPECT_TRUE(Owner.expired());
			if (bThreaded) { Executor.SetInlineMode(); Thread.Stop(); }
		}
	}

	TEST(FRHICommandListTests, DiscardedRecordingCancelsItsUnresolvedGPUSignal)
	{
		FRHIGPUSyncPointRef Signal;
		{
			FRHICommandList Commands;
			Signal = Commands.BeginGPUSubmission({});
			Commands.EndGPUSubmission();
			Commands.FinishRecording();
			EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Pending);
		}
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Canceled);
	}

	TEST(FRHICommandListTests, RecordingOwnsExactDeduplicatedUnassociatedDependencies)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		const auto First = FRHIGPUSyncPoint::Create(), Second = FRHIGPUSyncPoint::Create();
		FRHIGPUSubmissionDesc Desc{.Waits = {First, Second, First}};
		Commands.BeginGPUSubmission(Desc);
		Commands.EndGPUSubmission();
		Desc.Waits.clear();
		Executor.Submit({}, ERHISubmitFlags::None);
		Executor.CreateFence().Wait();
		EXPECT_EQ(Context.SubmissionWaits, (std::vector<FRHIGPUSyncPointRef>{First, Second}));
		EXPECT_EQ(First.GetState(), ERHIGPUSubmissionState::Pending);
		EXPECT_EQ(Second.GetState(), ERHIGPUSubmissionState::Pending);
	}

	TEST(FRHICommandListTests, AsyncFiniteListsPublishOutOfOrderAndReplayInRegistrationOrder)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Immediate = Executor.GetImmediateCommandList();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		auto Record = [](float X) {
			FRHICommandList List;
			List.SwitchPipeline(ERHIPipeline::Graphics);
			List.SetViewport(X, 0, 0, 16, 16, 1);
			List.SwitchPipeline(ERHIPipeline::None);
			List.FinishRecording();
			return List;
		};
		FThreadEvent PrefixRan;
		Immediate.EnqueueLambda([&] { PrefixRan.Trigger(); });
		Tasks::FTaskEvent AllowFirst("Test.PublishFirst");
		auto First = Tasks::Launch("Test.RecordFirst", [=] { return Record(1); }, Tasks::Prerequisites(AllowFirst));
		auto Second = Tasks::Launch("Test.RecordSecond", [=] { return Record(2); });
		ASSERT_TRUE(Second.Wait());
		Immediate.QueueAsyncCommandList(std::move(First));
		Immediate.QueueAsyncCommandList(std::move(Second));
		Immediate.SetViewport(3, 0, 0, 16, 16, 1);
		const auto Serial = Immediate.DispatchToRHIThread();
		EXPECT_FALSE(Executor.CreateFence(Serial).IsComplete());
		EXPECT_TRUE(PrefixRan.WaitFor(5));
		FRHIThreadWork LaterWork;
		std::atomic<bool> LaterRan = false;
		LaterWork.Execute = [&] { LaterRan.store(true); };
		const auto LaterSerial = Thread.Enqueue(std::move(LaterWork));
		FThreadEvent IndependentRan;
		auto Independent = Tasks::Launch("Test.RHIOwnerAvailable", [&] { IndependentRan.Trigger(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(IndependentRan.WaitFor(5));
		EXPECT_FALSE(LaterRan.load());
		AllowFirst.Trigger();
		Executor.CreateFence(Serial).Wait();
		Thread.WaitForSerial(LaterSerial);
		EXPECT_TRUE(LaterRan.load());
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport1", "Viewport2", "Viewport3"}));
		const auto Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 9u);
		EXPECT_EQ(Stats.PendingPayloadBytes, 0u);
		EXPECT_EQ(Stats.PeakQueuePayloadBytes, Stats.RecordedPayloadBytes);
		Executor.SetInlineMode();
		Thread.Stop();
	}

	TEST(FRHICommandListTests, FinalizeFailureReleasesReplayOwnerAndDoesNotSubmit)
	{
		struct FContext final : FRecordingCommandContext
		{
			std::weak_ptr<void> LastOwner;
			auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
			{
				FRecordingCommandContext::RHISetReplayStorageOwner(Owner);
				if (Owner) LastOwner = Owner;
			}
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{ throw std::runtime_error("intentional primary finalize failure"); }
		} Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandList List;
		List.SwitchPipeline(ERHIPipeline::Graphics);
		List.SetViewport(1, 0, 0, 16, 16, 1);
		List.FinishRecording();
		EXPECT_THROW(Executor.Submit({&List}, ERHISubmitFlags::SubmitToGPU), std::runtime_error);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport1"}));
		EXPECT_TRUE(Context.LastOwner.expired());
		EXPECT_FALSE(Context.bStorageAttached);
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
	}

	TEST(FRHICommandListTests, FiniteListsFinalizeBeforeBackendSubmission)
	{
		struct FBatch final : IRHIPlatformCommandBatch
		{
			std::shared_ptr<void> Storage;
		};
		struct FContext final : FRecordingCommandContext
		{
			std::shared_ptr<void> Storage;
			std::unique_ptr<IRHIPlatformCommandBatch> InFlight;
			auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
			{ Storage = std::move(Owner); }
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("Finalize");
				auto Batch = std::make_unique<FBatch>();
				Batch->Storage = Storage;
				return Batch;
			}
			auto RHISubmitCommandLists(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override
			{
				Operations.emplace_back("Submit");
				InFlight = std::move(Batch);
			}
		} Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandList First, Second;
		for (auto* List : {&First, &Second})
		{
			List->SwitchPipeline(ERHIPipeline::Graphics);
			List->SetViewport(List == &First ? 1.f : 2.f, 0, 0, 16, 16, 1);
			List->FinishRecording();
		}
		EXPECT_TRUE(Context.Operations.empty());
		const auto Serial = Executor.Submit({&First, &Second}, ERHISubmitFlags::SubmitToGPU);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport1", "Viewport2", "Finalize", "Submit"}));
		EXPECT_TRUE(Executor.CreateFence(Serial).IsComplete());
		ASSERT_TRUE(Context.InFlight);
		std::weak_ptr<void> Owner = static_cast<FBatch&>(*Context.InFlight).Storage;
		EXPECT_FALSE(Owner.expired());
		Context.InFlight.reset();
		EXPECT_TRUE(Owner.expired());
	}

	TEST(FRHICommandListTests, FinishRecordingDoesNotSubmitOrExecute)
	{
		FRHICommandListExecutor Executor;
		FRHICommandList CommandList;
		bool bExecuted = false;
		CommandList.EnqueueLambda([&bExecuted]() { bExecuted = true; });

		CommandList.FinishRecording();

		EXPECT_TRUE(CommandList.IsFinished());
		EXPECT_FALSE(bExecuted);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
	}

	TEST(FRHICommandListTests, SubCommandListsPreserveOnePassAndOrderedPayloadOwnership)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginDiagnosticRegion("ParallelPass");
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Parent");
		std::vector<int> Order;
		int Destroyed = 0;
		Parent.EnqueueLambda([&] { Order.push_back(0); });
		const auto Before = Parent.GetNumRecordedCommands();
		FRHICommandList::FChildren Children;
		auto& First = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		auto& Second = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		Second.EnqueueLambda([&] { Order.push_back(2); });
		Second.Draw(FRHIDrawArguments{.VertexCount = 3});
		Second.FinishRecording();
		First.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(1), FCountedDelete{&Destroyed}), &Order] { Order.push_back(*Owned); }, sizeof(int));
		First.FinishRecording();
		Parent.InsertParallelRenderPass(Pass, std::move(Children));
		Pass.reset();
		EXPECT_EQ(Parent.GetNumRecordedCommands(), Before + 4); // One pass plus three child commands.
		EXPECT_EQ(Parent.GetNumRecordedDrawCommands(), 1u);
		EXPECT_FALSE(Parent.IsInsideRenderPass());
		EXPECT_EQ(Destroyed, 0);
		EXPECT_TRUE(Order.empty());
		Parent.EnqueueLambda([&] { Order.push_back(3); });
		Parent.EndDiagnosticRegion();
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Order, (std::vector<int>{0, 1, 2, 3}));
		EXPECT_EQ(Destroyed, 1);
		EXPECT_EQ(std::ranges::count(Context.Operations, "BeginRenderPass"), 1);
		EXPECT_EQ(std::ranges::count(Context.Operations, "EndRenderPass"), 1);
		EXPECT_TRUE(Context.ObservedDrawArguments.has_value());
	}

	namespace
	{
		class FParallelTestContext : public FRecordingCommandContext, public FIndirectTestRHI
		{
		public:
			FThreadEvent FirstEntered, SecondFinalized;
			std::array<std::thread::id, 2> TranslateThreads;
			std::thread::id ParentThread;
			std::vector<uint32> Finalized;
			std::mutex FinalizeMutex;
			bool bExpectSecondFinalize = true;
			uint32 ParallelBegins = 0;

			struct FChildResult final : IRHIPlatformRenderPassChild
			{
				std::vector<std::string> Operations;
				std::vector<std::shared_ptr<void>> GPUStorage;
			};

			class FChild final : public FRecordingCommandContext
			{
			public:
				explicit FChild(FParallelTestContext& InParent) : Parent(InParent)
				{ bRetainGPUStorage = Parent.bRetainGPUStorage; }
				auto RHIDraw(const FRHIDrawArguments& Args) -> void override
				{
					EXPECT_TRUE(IsExecutingRHICommands());
					EXPECT_TRUE(bStorageAttached);
					if (Args.VertexCount > 2)
					{
						FRecordingCommandContext::RHIDraw(Args);
						return;
					}
					Parent.TranslateThreads[Args.VertexCount - 1] = std::this_thread::get_id();
					if (Args.VertexCount == 1)
					{
						Parent.FirstEntered.Trigger();
						if (Parent.bExpectSecondFinalize) EXPECT_TRUE(Parent.SecondFinalized.WaitFor(5));
					}
					else EXPECT_TRUE(Parent.FirstEntered.WaitFor(5));
					FRecordingCommandContext::RHIDraw(Args);
				}
				FParallelTestContext& Parent;
			};

			auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState&) noexcept -> std::unique_ptr<IRHICommandContext> override
			{ return std::make_unique<FChild>(*this); }
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				require(Args.bRenderPassChild && Args.Graphics && !Args.AsyncCompute);
				auto Context = std::move(Args.Graphics);
				auto& Child = static_cast<FChild&>(*Context);
				require(Child.ObservedDrawArguments);
				const uint32 Id = Child.ObservedDrawArguments->VertexCount;
				std::lock_guard Lock(FinalizeMutex);
				Finalized.push_back(Id);
				if (Id == 2) SecondFinalized.Trigger();
				EXPECT_FALSE(Child.bStorageAttached);
				auto Result = std::make_unique<FChildResult>();
				Result->Operations = std::move(Child.Operations);
				Result->GPUStorage = std::move(Child.GPUStorage);
				return {.RenderPassChild = std::move(Result)};
			}
			auto RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
				std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void override
			{
				EXPECT_EQ(std::this_thread::get_id(), ParentThread);
				for (auto& Result : Children)
				{
					auto& Child = static_cast<FChildResult&>(*Result);
					GPUStorage.append_range(Child.GPUStorage);
					Operations.append_range(Child.Operations);
				}
				RHIEndRenderPass();
			}
			auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
				-> std::unique_ptr<FRHIParallelRenderPassState> override
			{
				++ParallelBegins;
				ParentThread = std::this_thread::get_id();
				RHIBeginRenderPass(Info, Name);
				return std::make_unique<FRHIParallelRenderPassState>();
			}
		};

		struct FScopedTranslateBudget
		{
			FRHIRenderPassTranslationProbe Probe;
			explicit FScopedTranslateBudget(int32 Budget) : Probe{.MaxCommandsPerTranslate = Budget}
			{ SetRenderPassTranslationProbe(&Probe); }
			~FScopedTranslateBudget() { SetRenderPassTranslationProbe(nullptr); }
		};

		auto RecordTwoChildDraws(FRHICommandList& Parent, bool* LambdaExecuted = nullptr) -> void
		{
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Children");
			FRHICommandList::FChildren Children;
			for (uint32 Id : {1u, 2u})
			{
				auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
				Child.Draw({.VertexCount = Id});
				if (Id == 2 && LambdaExecuted) Child.EnqueueLambda([LambdaExecuted] { *LambdaExecuted = true; });
				Child.FinishRecording();
			}
			Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		}
	}

	TEST(FRHICommandListTests, ParallelWorkersTransferIndependentBindingLeases)
	{
		FScopedTranslateBudget Budget(-1);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FParallelTestContext Context;
		Context.bRetainGPUStorage = true;
		FScopedDynamicRHI Active(Context);
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "ChildLeases");
		FRHICommandList::FChildren Children;
		auto First = MakeRefCount<FTestBuffer>(16);
		auto Second = MakeRefCount<FTestBuffer>(16);
		for (uint32 Id : {1u, 2u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.BindVertexBuffer(0, Id == 1 ? First : Second, 0);
			Child.Draw({.VertexCount = Id});
			Child.FinishRecording();
		}
		Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.GPUStorage.size(), 3u);
		EXPECT_EQ(First->GetRefCount(), 2u);
		EXPECT_EQ(Second->GetRefCount(), 2u);
		Context.GPUStorage[1].reset();
		EXPECT_EQ(First->GetRefCount(), 1u);
		EXPECT_EQ(Second->GetRefCount(), 2u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Second->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, ParallelTranslateJobsFinalizeInReverseAndExecuteInInputOrder)
	{
		FScopedTranslateBudget Budget(-1);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		for (bool bThreaded : {false, true})
		{
			FParallelTestContext Context;
			FScopedDynamicRHI ScopedRHI(Context);
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			RecordTwoChildDraws(Executor.GetImmediateCommandList());
			Executor.Submit({}, ERHISubmitFlags::FlushRHIThread);
			EXPECT_EQ(Context.ParallelBegins, 1u);
			EXPECT_NE(Context.TranslateThreads[0], Context.TranslateThreads[1]);
			EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw1", "Draw2", "EndRenderPass"}));
		}
	}

	TEST(FRHICommandListTests, GroupedTranslatePreservesUnevenChildRangesWhenSecondContextFinishesFirst)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FParallelTestContext Context;
		FScopedDynamicRHI ScopedRHI(Context);
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Grouped");
		FRHICommandList::FChildren Children;
		for (uint32 Id : {9u, 8u, 7u, 1u, 6u, 5u, 2u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.Draw({.VertexCount = Id});
			Child.FinishRecording();
		}
		Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		FScopedTranslateBudget Budget(4);
		Executor.Submit({}, ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw9", "Draw8", "Draw7",
			"Draw1", "Draw6", "Draw5", "Draw2", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, DefaultTranslationBudgetKeepsExactFitAndOversizedListsIntact)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FParallelTestContext Context;
		FScopedDynamicRHI ScopedRHI(Context);
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Budget");
		FRHICommandList::FChildren Children;
		uint32 Id = 3;
		for (const uint32 Commands : {100u, 156u, 257u, 1u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			for (uint32 Index = 0; Index < Commands; ++Index) Child.Draw({.VertexCount = Id});
			Child.FinishRecording();
			ASSERT_EQ(Child.GetNumRecordedCommands(), Commands);
			++Id;
		}
		Parent.InsertParallelRenderPass(Pass, std::move(Children));
		Executor.Submit({}, ERHISubmitFlags::FlushRHIThread);
		std::ranges::sort(Context.Finalized);
		EXPECT_EQ(Context.Finalized, (std::vector<uint32>{4, 5, 6}));
		EXPECT_EQ(Context.Operations.size(), 516u);
	}

	template<typename T>
	constexpr bool ExposesParentRecording =
		requires(T& List) { List.EnqueueLambda([] {}); } ||
		requires(T& List) { List.SwitchPipeline(ERHIPipeline::AsyncCompute); } ||
		requires(T& List) { List.EndRenderPass(); } ||
		requires(T& List, FGraphicsPipelineStateRef PSO) { List.SetGraphicsPipelineState(PSO); } ||
		requires(T& List) { List.SetShaderParameters(nullptr, {}); };

	static_assert(!ExposesParentRecording<FRHIIndependentSubCommandList>);
	static_assert(!std::is_convertible_v<FRHIIndependentSubCommandList&, FRHICommandListBase&>);

	TEST(FRHICommandListTests, IndependentChildRejectsParentOnlyBindingsDuringRecording)
	{
		class FParentOnlyRHI final : public FIndirectTestRHI
		{
			auto RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource>) const -> bool override { return false; }
		} RHI;
		FScopedDynamicRHI ScopedRHI(RHI);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Bindings");
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
		const auto Batch = FRHIShaderParameterBatch::Create(Shader, {});
		ASSERT_TRUE(Batch);
		FRHISubCommandList Ordinary(Pass);
		Ordinary.SetPreparedShaderParameters(Batch);
		Ordinary.FinishRecording();
		EXPECT_FALSE(Ordinary.AllowsIndependentTranslation());
		FRHIIndependentSubCommandList Independent(Pass);
		EXPECT_DEATH(Independent.SetPreparedShaderParameters(Batch), "Independent child recording");
		Independent.FinishRecording();
	}

	TEST(FRHICommandListTests, IndependentChildTranslatesBeforeLaterChildFinishesRecording)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		for (int32 Budget : {256, -1})
		{
			FScopedTranslateBudget ScopedBudget(Budget);
			FParallelTestContext Context;
			Context.bExpectSecondFinalize = false;
			FScopedDynamicRHI ScopedRHI(Context);
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "EarlyTranslation");
			FRHICommandList::FIndependentChildren Children;
			auto& A = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& B = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& C = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			A.Draw({.VertexCount = 1});
			A.FinishRecording();
			Parent.InsertIndependentRenderPass(Pass, std::move(Children));
			std::atomic<bool> SuffixExecuted = false;
			Parent.EnqueueLambda([&] { SuffixExecuted = true; });
			const auto Serial = Executor.Submit({}, ERHISubmitFlags::None);
			EXPECT_TRUE(Context.FirstEntered.WaitFor(5));
			C.Draw({.VertexCount = 3});
			C.FinishRecording();
			FThreadEvent LocalRan;
			auto Local = Tasks::Launch("Test.IndependentRHILocalWork", [&] {
				EXPECT_TRUE(IsInRHIThread());
				EXPECT_FALSE(IsExecutingRHICommands());
				LocalRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue);
			EXPECT_TRUE(LocalRan.WaitFor(5));
			EXPECT_FALSE(SuffixExecuted.load());
			Thread.BeginDrain();
			B.Draw({.VertexCount = 2});
			B.FinishRecording();
			Executor.CreateFence(Serial).Wait();
			EXPECT_TRUE(SuffixExecuted.load());
			EXPECT_TRUE(Local.Wait());
			EXPECT_EQ(Context.Finalized.size(), Budget < 0 ? 3u : 1u);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw1", "Draw2", "Draw3", "EndRenderPass"}));
		}
	}

	TEST(FRHICommandListTests, PendingChildPublishesAfterSubmitAndParentSuffixWaits)
	{
		FScopedTranslateBudget Budget(-1);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		for (bool LateSerial : {false, true})
		{
			FParallelTestContext Context;
			FScopedDynamicRHI ScopedRHI(Context);
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Pending");
			Tasks::FTaskEvent AllowRecording("Test.SecondChild");
			Context.bExpectSecondFinalize = !LateSerial;
			FRHICommandList::FChildren Children;
			auto& First = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			First.Draw({.VertexCount = 1});
			First.FinishRecording();
			auto& Second = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			bool SerialCommand = false;
			auto SecondDone = Tasks::Launch("Test.RecordSecond", [&] {
				Second.Draw({.VertexCount = 2});
				if (LateSerial) Second.EnqueueLambda([&] { SerialCommand = true; });
				Second.FinishRecording();
			}, Tasks::Prerequisites(AllowRecording));
			Parent.InsertParallelRenderPass(Pass, std::move(Children));
			bool Suffix = false;
			Parent.EnqueueLambda([&] {
				EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw1", "Draw2", "EndRenderPass"}));
				Suffix = true;
			});
			const auto Serial = Executor.Submit({}, ERHISubmitFlags::None);
			AllowRecording.Trigger();
			Executor.CreateFence(Serial).Wait();
			EXPECT_TRUE(Suffix);
			EXPECT_EQ(Parent.GetNumRecordedDrawCommands(), 2u);
			EXPECT_EQ(SerialCommand, LateSerial);
			const auto Stats = Executor.GetStats();
			EXPECT_EQ(Stats.PendingPayloadBytes, 0u);
			EXPECT_EQ(Stats.PeakQueuePayloadBytes, Stats.RecordedPayloadBytes);
			EXPECT_EQ(Context.ParallelBegins, LateSerial ? 0u : 1u);
			if (!LateSerial) EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
		}
	}

	TEST(FRHICommandListTests, PrimaryResultsAndReversedChildChainsShareOneOrderedSubmission)
	{
		struct FResult final : IRHIPlatformCommandBatch {};
		struct FContext final : FParallelTestContext
		{
			auto RHIGetCommandContext(FRHIGetCommandContextArgs Args) noexcept -> std::unique_ptr<IRHICommandContext> override
			{
				EXPECT_EQ(Args.Pipeline, ERHIPipeline::Graphics);
				EXPECT_FALSE(Args.bIndependent);
				Operations.emplace_back("Acquire");
				return std::make_unique<FRecordingCommandContext>();
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				if (Args.bRenderPassChild) return FParallelTestContext::RHIFinalizeContexts(std::move(Args));
				require(Args.Graphics && !Args.AsyncCompute);
				Args.Graphics.reset();
				Operations.emplace_back("Finalize");
				return {.Graphics = std::make_unique<FResult>()};
			}
			auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch> Result) -> void override
			{
				EXPECT_TRUE(Result);
				Operations.emplace_back("Enqueue");
			}
		};
		FScopedTranslateBudget Budget(-1);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		for (bool bThreaded : {false, true})
		{
			FContext Context;
			FScopedDynamicRHI ScopedRHI(Context);
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			auto& Parent = Executor.GetImmediateCommandList();
			auto QueuePrimary = [&] {
				FRHICommandList List;
				List.EnqueueLambda([&] { Context.Operations.emplace_back("Primary"); });
				List.FinishRecording();
				Parent.QueueCommandList(std::move(List));
			};
			QueuePrimary();
			RecordTwoChildDraws(Parent);
			QueuePrimary();
			Parent.EnqueueLambda([&] { Context.Operations.emplace_back("Suffix"); });
			auto Serial = Executor.Submit({}, ERHISubmitFlags::SubmitToGPU);
			Executor.CreateFence(Serial).Wait();
			EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"Acquire", "Primary", "Finalize", "Enqueue", "BeginRenderPass", "Draw1", "Draw2", "EndRenderPass",
				"Acquire", "Primary", "Finalize", "Enqueue", "Suffix", "SubmitToGPU"}));
		}
	}

	TEST(FRHICommandListTests, UnsupportedContextReplaysEligibleChildrenOnParent)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		RecordTwoChildDraws(Executor.GetImmediateCommandList());
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw1", "Draw2", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, ChildLambdaKeepsTheEntirePassOnSerialReplay)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FParallelTestContext Context;
		FScopedDynamicRHI ScopedRHI(Context);
		FRHICommandListExecutor Executor(Context);
		bool bExecuted = false;
		RecordTwoChildDraws(Executor.GetImmediateCommandList(), &bExecuted);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_TRUE(bExecuted);
		EXPECT_EQ(Context.ParallelBegins, 0u);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "Draw1", "Draw2", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, AbandonedParallelPassReleasesAttachmentsAndChildrenWithoutReplay)
	{
		auto Texture = MakeRefCount<FRHITexture>();
		FRHIRenderPassInfo Info;
		Info.ColorRenderTargets[0] = Texture.GetReference();
		std::weak_ptr<const FRHIParallelRenderPassInfo> Lifetime;
		int Destroyed = 0;
		bool bExecuted = false;
		{
			FRHICommandList Parent;
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, "Abandoned");
			Lifetime = Pass;
			FRHICommandList::FChildren Children;
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(1), FCountedDelete{&Destroyed}),
				&bExecuted] { bExecuted = true; }, sizeof(int));
			Child.FinishRecording();
			Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
			EXPECT_FALSE(Lifetime.expired());
			EXPECT_GT(Texture->GetRefCount(), 1u);
			EXPECT_EQ(Destroyed, 0);
		}
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ(Texture->GetRefCount(), 1u);
		EXPECT_EQ(Destroyed, 1);
		EXPECT_FALSE(bExecuted);
	}

	TEST(FRHICommandListTests, AbandonedPendingPassDrainsItsRecordingBeforeDestroyingChildStorage)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		Tasks::FTaskEvent AllowRecording("Test.AllowAbandonedRecording");
		auto Parent = std::make_unique<FRHICommandList>();
		Parent->SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "AbandonedPending");
		FRHICommandList::FChildren Children;
		auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		int Destroyed = 0;
		auto Done = Tasks::Launch("Test.AbandonedRecording", [&] {
			Child.EnqueueLambda([Owner = std::unique_ptr<int, FCountedDelete>(new int(1), {&Destroyed})] { ADD_FAILURE(); }, sizeof(int));
			Child.FinishRecording();
		}, Tasks::Prerequisites(AllowRecording));
		Parent->InsertParallelRenderPass(Pass, std::move(Children));
		FThreadEvent Dropping;
		std::thread Discard([&] { Dropping.Trigger(); Parent.reset(); });
		Dropping.Wait();
		AllowRecording.Trigger();
		Discard.join();
		EXPECT_TRUE(Done.IsCompleted());
		EXPECT_EQ(Destroyed, 1);
	}

	TEST(FRHICommandListTests, EmptyParallelPassStillExecutesItsAttachmentOperations)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.InsertParallelRenderPass(std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Empty"), {});
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, SubCommandListsCannotBeSubmittedIndependently)
	{
		FRHICommandList Parent;
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginRenderPass({}, "Parent");
		FRHISubCommandList Child(Parent.GetActiveRenderPass());
		Child.FinishRecording();
		FRHICommandListExecutor Executor;
		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(std::move(Child)), "Command list is not finished or is a render-pass child");
		std::vector<FRHICommandList*> Lists{&Child};
		EXPECT_DEATH(Executor.Submit(Lists, ERHISubmitFlags::None), "InvalidCommandList");
		Parent.EndRenderPass();
	}

	TEST(FRHICommandListTests, SubCommandListsRejectWrongPassAndNesting)
	{
		FRHICommandList Parent;
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "First");
		auto Other = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Other");
		FRHICommandList::FChildren Children;
		auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		EXPECT_DEATH(Child.EndRenderPass(), "");
		Child.FinishRecording();
		EXPECT_DEATH(Parent.InsertParallelRenderPass(Other, std::move(Children)), "");
		Parent.BeginRenderPass({}, "Outer");
		EXPECT_DEATH(Parent.InsertParallelRenderPass(Pass, std::move(Children)), "");
		EXPECT_DEATH(Parent.ExecuteRenderPassChildren(std::move(Children)), "");
		Parent.EndRenderPass();
	}

	TEST(FRHICommandListTests, ImmediateInsertionPreservesPrimaryTimelineOrder)
	{
		FRHICommandListExecutor Executor;
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		std::vector<char> ReplayOrder;

		Immediate.EnqueueLambda([&ReplayOrder]() { ReplayOrder.push_back('A'); });
		FRHICommandList Parallel;
		Parallel.EnqueueLambda([&ReplayOrder]() { ReplayOrder.push_back('P'); });
		Parallel.FinishRecording();
		Immediate.QueueCommandList(std::move(Parallel));
		Immediate.EnqueueLambda([&ReplayOrder]() { ReplayOrder.push_back('B'); });

		const uint64 Serial = Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(ReplayOrder, (std::vector<char>{'A', 'P', 'B'}));
		EXPECT_EQ(Serial, 1u);
		EXPECT_EQ(Executor.GetCompletedSerial(), Serial);
	}

	TEST(FRHICommandListTests, AdditionalListsAppendInArgumentOrder)
	{
		FRHICommandListExecutor Executor;
		std::vector<int> ReplayOrder;
		Executor.GetImmediateCommandList().EnqueueLambda(
			[&ReplayOrder]() { ReplayOrder.push_back(0); });

		FRHICommandList First;
		First.EnqueueLambda([&ReplayOrder]() { ReplayOrder.push_back(1); });
		First.FinishRecording();
		FRHICommandList Second;
		Second.EnqueueLambda([&ReplayOrder]() { ReplayOrder.push_back(2); });
		Second.FinishRecording();

		Executor.Submit({&First, &Second}, ERHISubmitFlags::None);

		EXPECT_EQ(ReplayOrder, (std::vector<int>{0, 1, 2}));
	}

	TEST(FRHICommandListTests, SmallCommandsReplayAcrossStorageBlocks)
	{
		struct FStep
		{
			size_t* Counter;
			void operator()() const { ++*Counter; }
		};
		FRHICommandListExecutor Executor;
		auto& Commands = Executor.GetImmediateCommandList();
		size_t Counts[1024]{};
		for (auto& Count : Counts) Commands.EnqueueLambda(FStep{&Count});
		EXPECT_EQ(Commands.GetNumRecordedCommands(), std::size(Counts));
		Executor.Submit({}, ERHISubmitFlags::None);
		for (auto Count : Counts) EXPECT_EQ(Count, 1u);
		EXPECT_EQ(Executor.GetStats().RecordedPayloadBytes, sizeof(FStep) * std::size(Counts));
	}

	TEST(FRHICommandListTests, ExecuteAndDestructReleasesCapturesBeforeNextCommand)
	{
		for (bool bThreaded : {false, true})
		{
			FRecordingCommandContext Context;
			Context.bRetainGPUStorage = true;
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			auto& Commands = Executor.GetImmediateCommandList();
			auto Buffer = MakeRefCount<FTestBuffer>(16);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BindVertexBuffer(0, Buffer, 0);
			int Releases = 0;
			Commands.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(7), {&Releases})]
			{
				EXPECT_EQ(*Owned, 7);
			}, sizeof(int));
			Commands.EnqueueLambda([&]
			{
				EXPECT_EQ(Releases, 1);
				EXPECT_EQ(Buffer->GetRefCount(), 2u);
			});
			Executor.Submit({}, ERHISubmitFlags::FlushRHIThread);
			EXPECT_EQ(Releases, 1);
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			Context.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
			if (bThreaded)
			{
				Executor.SetInlineMode();
				Thread.Stop();
			}
		}
	}

	TEST(FRHICommandListTests, AlignedCommandsRetireOnceOnReplayDiscardAndFailure)
	{
		struct alignas(std::max_align_t) FCommand
		{
			int& Calls;
			int& Releases;
			int Index;

			FCommand(int& InCalls, int& InReleases, int InIndex)
				: Calls(InCalls), Releases(InReleases), Index(InIndex) {}
			FCommand(FCommand&& Other) noexcept
				: Calls(Other.Calls), Releases(Other.Releases), Index(std::exchange(Other.Index, -1)) {}
			~FCommand() { if (Index >= 0) ++Releases; }
			void operator()() const
			{
				EXPECT_EQ(reinterpret_cast<uintptr_t>(this) % alignof(FCommand), 0u);
				EXPECT_EQ(Calls++, Index);
			}
		};

		enum class EPath { Replay, Discard, Fail };
		for (auto Path : {EPath::Replay, EPath::Discard, EPath::Fail})
		{
			int Calls = 0;
			int Releases[2]{};
			int FailedReleases = 0;
			{
				FRHICommandListExecutor Executor;
				auto& Commands = Executor.GetImmediateCommandList();
				Commands.EnqueueLambda([] {});
				Commands.EnqueueLambda(FCommand(Calls, Releases[0], 0), 0);
				if (Path == EPath::Fail)
					Commands.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(1), {&FailedReleases}), &Releases]
					{
						EXPECT_EQ(Releases[0], 1);
						throw std::runtime_error("intentional replay failure");
					}, sizeof(int));
				Commands.EnqueueLambda(FCommand(Calls, Releases[1], 1), 0);
				if (Path == EPath::Replay)
				{
					Executor.Submit({}, ERHISubmitFlags::None);
				}
				else if (Path == EPath::Fail)
				{
					EXPECT_THROW(Executor.Submit({}, ERHISubmitFlags::None), std::runtime_error);
				}
			}
			EXPECT_EQ(Calls, Path == EPath::Replay ? 2 : Path == EPath::Fail ? 1 : 0);
			EXPECT_EQ(Releases[0], 1);
			EXPECT_EQ(Releases[1], 1);
			EXPECT_EQ(FailedReleases, Path == EPath::Fail ? 1 : 0);
		}
	}

	TEST(FRHICommandListTests, OwnedCallableSurvivesCreatingScope)
	{
		FRHICommandListExecutor Executor;
		FByteBuffer Replayed;
		{
			FByteBuffer Owned = MakeByteVector({1, 2, 3, 4});
			const size_t OwnedPayloadBytes = Owned.capacity();
			auto Callable = [Owned = std::move(Owned), &Replayed]() { Replayed = Owned; };
			Executor.GetImmediateCommandList().EnqueueLambda(
				std::move(Callable), OwnedPayloadBytes);
		}
		EXPECT_TRUE(Replayed.empty());

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Replayed, MakeByteVector({1, 2, 3, 4}));
	}

	TEST(FRHICommandListTests, BatchRetainsResourcesUntilReplayCompletes)
	{
		FRHICommandListExecutor Executor;
		bool bDestroyed = false;
		bool bObservedDuringReplay = false;
		TRefCountPtr<FTrackedRHIResource> Resource =
			MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = Resource, &bObservedDuringReplay]() {
				bObservedDuringReplay = Owned.GetReference() != nullptr;
			}, 0);
		Resource = nullptr;

		EXPECT_FALSE(bDestroyed);
		Executor.Submit({}, ERHISubmitFlags::DeleteResources);

		EXPECT_TRUE(bObservedDuringReplay);
		EXPECT_TRUE(bDestroyed);
	}

	TEST(FRHICommandListTests, QueueTransferCommandsOwnTheirPairAndPreserveReplayOrder)
	{
		struct FTransfer : FRHIQueueTransfer { FTransfer() : FRHIQueueTransfer({0}, {1}) {} };
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Pair = std::make_shared<FTransfer>();
		std::weak_ptr<FRHIQueueTransfer> Observer = Pair;
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.ReleaseQueueOwnership(Pair);
		Commands.AcquireQueueOwnership(Pair);
		Pair.reset();
		EXPECT_FALSE(Observer.expired());
		EXPECT_TRUE(Context.Operations.empty());
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"ReleaseQueueOwnership", "AcquireQueueOwnership"}));
		EXPECT_TRUE(Observer.expired());
	}

	TEST(FRHICommandListTests, DiscardedQueueTransferCommandsReleaseTheirPairWithoutReplay)
	{
		struct FTransfer : FRHIQueueTransfer { FTransfer() : FRHIQueueTransfer({0}, {1}) {} };
		std::weak_ptr<FRHIQueueTransfer> Observer;
		{
			FRHICommandList Commands;
			auto Pair = std::make_shared<FTransfer>();
			Observer = Pair;
			Commands.ReleaseQueueOwnership(Pair);
			Commands.AcquireQueueOwnership(Pair);
			Commands.FinishRecording();
			Pair.reset();
			EXPECT_FALSE(Observer.expired());
		}
		EXPECT_TRUE(Observer.expired());
	}

	TEST(FRHICommandListTests, BackendRetainsOnlyGPUResourcesAcrossCPUCompletionWithoutSubmission)
	{
		FRecordingCommandContext Context;
		Context.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Context);
		bool bDestroyed = false;
		auto Resource = MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda([Owned = Resource] {}, 0);
		auto Buffer = MakeRefCount<FTestBuffer>(16);
		Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
		Executor.GetImmediateCommandList().BindVertexBuffer(0, Buffer, 0);
		Resource = nullptr;
		Executor.Submit({}, ERHISubmitFlags::DeleteResources);
		EXPECT_EQ(Executor.GetCompletedSerial(), Executor.GetLastSubmittedSerial());
		EXPECT_TRUE(bDestroyed);
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		ASSERT_EQ(Context.GPUStorage.size(), 1u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, FinalReleasePermanentlyClosesResourceLifetime)
	{
		bool bDestroyed = false;
		auto* Resource = new FTrackedRHIResource(bDestroyed);
		EXPECT_EQ(Resource->AddRef(), 1u);
		EXPECT_EQ(Resource->Release(), 0u);
		EXPECT_EQ(Resource->GetRefCount(), 0u);

		EXPECT_DEATH_IF_SUPPORTED(Resource->AddRef(), "");
		RHIFlushDeferredResources();

		EXPECT_TRUE(bDestroyed);
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), 0u);
	}

	TEST(FRHICommandListTests, RejectsQueueBeforeFinishAndDoubleAdmission)
	{
		FRHICommandListExecutor Executor;
		FRHICommandList CommandList;

		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList)), "Command list is not finished or is a render-pass child");
		CommandList.FinishRecording();
		Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList));
		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList)), "Command list is not finished or is a render-pass child");
	}

	TEST(FRHICommandListTests, FinishedListsMoveWithoutCopyingTheirCommands)
	{
		FRHICommandListExecutor Executor;
		bool bExecuted = false;
		FRHICommandList Source;
		Source.EnqueueLambda([&bExecuted]() { bExecuted = true; });
		Source.FinishRecording();

		FRHICommandList Destination(std::move(Source));
		EXPECT_FALSE(Source.IsRecording());
		EXPECT_TRUE(Destination.IsFinished());
		Executor.GetImmediateCommandList().QueueCommandList(
			std::move(Destination));
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_TRUE(bExecuted);
	}

	TEST(FRHICommandListTests, RejectsRecordingAfterFinish)
	{
#if DO_CHECK
		FRHICommandList CommandList;
		CommandList.FinishRecording();

		EXPECT_DEATH(CommandList.EnqueueLambda([]() {}), "");
#else
		GTEST_SKIP() << "Ordinary check contracts are disabled in Shipping.";
#endif
	}

	TEST(FRHICommandListTests, DestroysOwnedCommandsOnceAfterReplay)
	{
		FRHICommandListExecutor Executor;
		int DestructionCount = 0;
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = std::unique_ptr<int, FCountedDelete>(
				new int(1), FCountedDelete{&DestructionCount})]() {},
			sizeof(int));

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(DestructionCount, 1);
	}

	TEST(FRHICommandListTests, RejectedListReleasesOwnedCommandsOnce)
	{
		FRHICommandListExecutor Executor;
		int DestructionCount = 0;
		{
			FRHICommandList Rejected;
			Rejected.EnqueueLambda(
				[Owned = std::unique_ptr<int, FCountedDelete>(
					new int(1), FCountedDelete{&DestructionCount})]() {},
				sizeof(int));
			EXPECT_DEATH(
				Executor.GetImmediateCommandList().QueueCommandList(
					std::move(Rejected)), "Command list is not finished or is a render-pass child");
			EXPECT_EQ(DestructionCount, 0);
		}

		EXPECT_EQ(DestructionCount, 1);
	}

	TEST(FRHICommandListTests, FenceTargetsTheLatestCompletedSubmission)
	{
		FRHICommandListExecutor Executor;
		Executor.GetImmediateCommandList().EnqueueLambda([]() {});
		const uint64 Serial = Executor.Submit({}, ERHISubmitFlags::None);
		const FRHICommandListFence Fence = Executor.CreateFence();

		EXPECT_EQ(Fence.GetTargetSerial(), Serial);
		EXPECT_TRUE(Fence.IsComplete());
		Fence.Wait();
	}

	TEST(FRHICommandListTests, FlushTypesDistinguishProducerDispatchAndSerialWait)
	{
		FRHICommandListExecutor Executor;
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		bool bExecuted = false;
		Immediate.EnqueueLambda([&bExecuted]() { bExecuted = true; });

		Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
		EXPECT_FALSE(bExecuted);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);

		Immediate.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread);
		EXPECT_TRUE(bExecuted);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 1u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);

		Immediate.EnqueueLambda([]() {});
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 2u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 2u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 1u);

		Immediate.EnqueueLambda([]() {});
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
			ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 3u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 3u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 2u);
	}

	TEST(FRHICommandListTests, ThreadedDispatchReturnsBeforeReplayAndFenceWaits)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		std::promise<void> ReleaseReplay;
		std::shared_future<void> ReplayGate = ReleaseReplay.get_future().share();
		std::atomic<bool> bReplayStarted = false;
		std::atomic<bool> bExecutedOnRHIThread = false;
		Executor.GetImmediateCommandList().EnqueueLambda(
			[ReplayGate, &bReplayStarted, &bExecutedOnRHIThread]() {
				bReplayStarted.store(true, std::memory_order_release);
				bExecutedOnRHIThread.store(IsInRHIThread(), std::memory_order_release);
				ReplayGate.wait();
			}, 0);

		EXPECT_TRUE(Executor.GetImmediateCommandList().IsRHIThreadEnabled());
		const uint64 Serial = Executor.GetImmediateCommandList().DispatchToRHIThread();
		while (!bReplayStarted.load(std::memory_order_acquire))
		{
			std::this_thread::yield();
		}
		EXPECT_LT(Executor.GetCompletedSerial(), Serial);
		EXPECT_EQ(Executor.GetStats().Mode, ERHICommandListExecutorMode::Threaded);

		ReleaseReplay.set_value();
		Executor.CreateFence().Wait();
		EXPECT_EQ(Executor.GetCompletedSerial(), Serial);
		EXPECT_TRUE(bExecutedOnRHIThread.load(std::memory_order_acquire));
	}

	TEST(FRHICommandListTests,
		ThreadedRapidDispatchAndFlushStressCompletesEverySubmission)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		constexpr uint32 SubmissionCount = 256;
		std::atomic<uint32> NextExpectedIndex = 0;
		std::atomic<bool> bObservedFIFO = true;

		for (uint32 Index = 0; Index < SubmissionCount; ++Index)
		{
			Immediate.EnqueueLambda([Index, &NextExpectedIndex, &bObservedFIFO]() {
				const uint32 ObservedIndex = NextExpectedIndex.fetch_add(
					1, std::memory_order_relaxed);
				if (ObservedIndex != Index)
				{
					bObservedFIFO.store(false, std::memory_order_relaxed);
				}
			});
			Immediate.ImmediateFlush(
				Index % 8 == 7
					? EImmediateFlushType::FlushRHIThread
					: EImmediateFlushType::DispatchToRHIThread);
		}
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);

		const FRHICommandListExecutorStats Stats = Executor.GetStats();
		EXPECT_TRUE(bObservedFIFO.load(std::memory_order_relaxed));
		EXPECT_EQ(NextExpectedIndex.load(std::memory_order_relaxed), SubmissionCount);
		EXPECT_EQ(Stats.RecordedCommandCount, SubmissionCount);
		EXPECT_EQ(Stats.SubmissionGroupCount, SubmissionCount);
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
		EXPECT_EQ(Stats.LastSubmittedSerial, Stats.CompletedSerial);
		EXPECT_GT(Stats.PeakQueueEntryCount, 0u);
	}

	TEST(FRHICommandListTests, PresentSubmitsTheFinalDrawBeforeFrameRetirement)
	{
		class FBoundaryContext final : public FRecordingCommandContext
		{
			auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealOffscreen");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
			auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealPresent");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
			auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealFrame");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
		};
		for (bool Threaded : {false, true})
		{
			FBoundaryContext Context;
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (Threaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			Executor.SubmitBeginFrame();
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(nullptr, nullptr);
			FRHICommandList LastDraw;
			LastDraw.SwitchPipeline(ERHIPipeline::Graphics);
			LastDraw.Draw({.VertexCount = 3});
			LastDraw.FinishRecording();
			Commands.QueueCommandList(std::move(LastDraw));
			const uint64 SerialBeforePresent = Executor.GetLastSubmittedSerial();
			Commands.EndDrawingViewport(nullptr, true, false);
			EXPECT_EQ(Executor.GetLastSubmittedSerial(), SerialBeforePresent);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Executor.GetFrameNumber(), 0u);
			Commands.EndDrawingViewport(nullptr, false, false);
			Executor.SubmitEndFrame();
			Executor.CreateFence().Wait();
			EXPECT_EQ(Executor.GetFrameNumber(), 1u);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginFrame", "SealOffscreen", "SubmitToGPU", "BeginDrawingViewport", "Draw3",
				"SealPresent", "SubmitToGPU", "EndDrawingViewport", "EndDrawingViewport",
				"SealFrame", "SubmitToGPU", "EndFrame"}));
			if (Threaded)
			{
				Executor.SetInlineMode();
				Thread.Stop();
			}
		}
	}

	TEST(FRHICommandListTests, ThreadedReplayMatchesInlineOrderedEvents)
	{
		FRecordingCommandContext InlineContext;
		FRHICommandListExecutor InlineExecutor(InlineContext);
		auto& InlineCommands = InlineExecutor.GetImmediateCommandList();
		InlineCommands.EnqueueLambda(
			[&InlineContext]() { InlineContext.Operations.emplace_back("Replay"); });
		InlineCommands.SwitchPipeline(
			ERHIPipeline::Graphics);
		InlineCommands.BeginDrawingViewport(
			nullptr, nullptr);
		InlineCommands.EndDrawingViewport(
			nullptr, true, true);
		FRHICommandList InlineAdditional;
		InlineAdditional.EnqueueLambda(
			[&InlineContext]() { InlineContext.Operations.emplace_back("Additional"); });
		InlineAdditional.FinishRecording();
		InlineExecutor.Submit(
			{&InlineAdditional}, ERHISubmitFlags::BeginFrame
				| ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::EndFrame);

		FRecordingCommandContext ThreadedContext;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor ThreadedExecutor(ThreadedContext, RHIThread);
		auto& ThreadedCommands = ThreadedExecutor.GetImmediateCommandList();
		ThreadedCommands.EnqueueLambda(
			[&ThreadedContext]() { ThreadedContext.Operations.emplace_back("Replay"); });
		ThreadedCommands.SwitchPipeline(
			ERHIPipeline::Graphics);
		ThreadedCommands.BeginDrawingViewport(
			nullptr, nullptr);
		ThreadedCommands.EndDrawingViewport(
			nullptr, true, true);
		FRHICommandList ThreadedAdditional;
		ThreadedAdditional.EnqueueLambda(
			[&ThreadedContext]() { ThreadedContext.Operations.emplace_back("Additional"); });
		ThreadedAdditional.FinishRecording();
		const uint64 Serial = ThreadedExecutor.Submit(
			{&ThreadedAdditional}, ERHISubmitFlags::BeginFrame
				| ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::EndFrame);
		ThreadedExecutor.CreateFence().Wait();

		EXPECT_EQ(ThreadedExecutor.GetCompletedSerial(), Serial);
		EXPECT_EQ(ThreadedContext.Operations, InlineContext.Operations);
		EXPECT_EQ(InlineContext.ObservedBeginFrameNumber, 0);
		EXPECT_EQ(ThreadedContext.ObservedBeginFrameNumber, 0);
		EXPECT_EQ(InlineExecutor.GetFrameNumber(), 1u);
		EXPECT_EQ(ThreadedExecutor.GetFrameNumber(), 1u);
		EXPECT_TRUE(InlineContext.ObservedPresent);
		EXPECT_TRUE(InlineContext.ObservedLockToVsync);
		EXPECT_TRUE(ThreadedContext.ObservedPresent);
		EXPECT_TRUE(ThreadedContext.ObservedLockToVsync);
		EXPECT_EQ(ThreadedContext.Operations, (std::vector<std::string>{
			"BeginFrame", "Replay", "BeginDrawingViewport", "EndDrawingViewport",
			"Additional", "SubmitToGPU", "EndFrame"}));
	}

	TEST(FRHICommandListTests,
		DiagnosticRegionsOwnNamesNestAndReplayEquallyInlineAndThreaded)
	{
		auto RecordRegions = [](FRHICommandListImmediate& Immediate) {
			std::string OuterName = "Outer";
			Immediate.BeginDiagnosticRegion(OuterName);
			OuterName = "Mutated";
			Immediate.BeginDiagnosticRegion("Inner");
			Immediate.EndDiagnosticRegion();
			Immediate.EndDiagnosticRegion();
		};

		FRecordingCommandContext InlineContext;
		FRHICommandListExecutor InlineExecutor(InlineContext);
		RecordRegions(InlineExecutor.GetImmediateCommandList());
		InlineExecutor.Submit({}, ERHISubmitFlags::None);

		FRecordingCommandContext ThreadedContext;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor ThreadedExecutor(ThreadedContext, RHIThread);
		RecordRegions(ThreadedExecutor.GetImmediateCommandList());
		const uint64 Serial = ThreadedExecutor.Submit({}, ERHISubmitFlags::None);
		ThreadedExecutor.CreateFence().Wait();

		const std::vector<std::string> Expected{
			"BeginRegion:Outer", "BeginRegion:Inner", "EndRegion", "EndRegion"};
		EXPECT_EQ(InlineContext.Operations, Expected);
		EXPECT_EQ(ThreadedContext.Operations, Expected);
		EXPECT_EQ(ThreadedExecutor.GetCompletedSerial(), Serial);
	}

	TEST(FRHICommandListTests,
		GPUTimingQueriesRetainOwnershipAndReplayEquallyInlineAndThreaded)
	{
		auto RecordTiming = [](FRHICommandListImmediate& Immediate,
			FRHIGPUTimingQuery* Query) {
			Immediate.BeginGPUTimingQuery(Query);
			Immediate.EnqueueLambda([]() {});
			Immediate.EndGPUTimingQuery(Query);
		};

		TRefCountPtr<FTestGPUTimingQuery> InlineQuery =
			MakeRefCount<FTestGPUTimingQuery>();
		FRecordingCommandContext InlineContext;
		FRHICommandListExecutor InlineExecutor(InlineContext);
		RecordTiming(InlineExecutor.GetImmediateCommandList(), InlineQuery);
		InlineExecutor.Submit({}, ERHISubmitFlags::None);

		TRefCountPtr<FTestGPUTimingQuery> ThreadedQuery =
			MakeRefCount<FTestGPUTimingQuery>();
		FRecordingCommandContext ThreadedContext;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor ThreadedExecutor(ThreadedContext, RHIThread);
		RecordTiming(ThreadedExecutor.GetImmediateCommandList(), ThreadedQuery);
		const uint64 Serial = ThreadedExecutor.Submit({}, ERHISubmitFlags::None);
		ThreadedExecutor.CreateFence().Wait();

		const std::vector<std::string> Expected{"BeginTiming", "EndTiming"};
		EXPECT_EQ(InlineContext.Operations, Expected);
		EXPECT_EQ(ThreadedContext.Operations, Expected);
		EXPECT_EQ(InlineContext.ObservedTimingQuery, InlineQuery.GetReference());
		EXPECT_EQ(ThreadedContext.ObservedTimingQuery, ThreadedQuery.GetReference());
		EXPECT_EQ(ThreadedExecutor.GetCompletedSerial(), Serial);
		EXPECT_EQ(InlineQuery->GetResult().State,
			ERHIGPUTimingResultState::Invalid);
		EXPECT_EQ(ThreadedQuery->GetResult().State,
			ERHIGPUTimingResultState::Invalid);

		RecordTiming(InlineExecutor.GetImmediateCommandList(), InlineQuery);
		InlineExecutor.Submit({}, ERHISubmitFlags::None);
	}

	TEST(FRHICommandListTests, GPUTimingReservationSurvivesRecordingAndCancelsOnDiscard)
	{
		auto Query = MakeRefCount<FTestGPUTimingQuery>();
		{
			FRHICommandList Commands;
			Commands.BeginGPUTimingQuery(Query);
			EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
			// This must execute even when Shipping removes check/checkf expressions.
			EXPECT_FALSE(Query->TryReserveRecording());
			Commands.EndGPUTimingQuery(Query);
			Commands.FinishRecording();
		}
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Invalid);
		EXPECT_TRUE(Query->TryReserveRecording());
		EXPECT_TRUE(Query->CommitRecording());
		EXPECT_FALSE(Query->TryReserveRecording());
		Query->PublishInvalid();
	}

	TEST(FRHICommandListTests,
		NestedGPUTimingQueriesReplayInStrictStackOrder)
	{
		auto RecordTiming = [](FRHICommandListImmediate& Immediate,
			FRHIGPUTimingQuery* Outer, FRHIGPUTimingQuery* Inner) {
			Immediate.BeginGPUTimingQuery(Outer);
			Immediate.BeginGPUTimingQuery(Inner);
			Immediate.EndGPUTimingQuery(Inner);
			Immediate.EndGPUTimingQuery(Outer);
		};

		TRefCountPtr<FTestGPUTimingQuery> Outer =
			MakeRefCount<FTestGPUTimingQuery>();
		TRefCountPtr<FTestGPUTimingQuery> Inner =
			MakeRefCount<FTestGPUTimingQuery>();
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		RecordTiming(Executor.GetImmediateCommandList(), Outer, Inner);
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"BeginTiming", "BeginTiming", "EndTiming", "EndTiming"}));
	}

	TEST(FRHICommandListTests, AsyncReadbackRecordsWithoutExecutingAndRejectsUnsupportedBackend)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Texture = MakeRefCount<FRHITexture>();
		auto Request = Executor.GetImmediateCommandList().EnqueueTextureReadback(Texture);
		EXPECT_TRUE(Context.Operations.empty());
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Pending);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Failed);
		EXPECT_TRUE(Context.Operations.empty()); // Never falls back to synchronous readback.
	}

	TEST(FRHICommandListTests, BufferReadbackIsDeferredAndRejectsInvalidRanges)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ReadbackSource", 16, 4, EBufferUsageFlags::SourceCopy));
		auto Request = std::make_shared<FRHIGPUBufferReadback>();
		Request->EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 8, 4);
		EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Pending); EXPECT_TRUE(Context.Operations.empty());
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Failed);
		for (const auto Offset : {1u, 16u, UINT32_MAX})
		{
			auto Invalid = std::make_shared<FRHIGPUBufferReadback>();
			Invalid->EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4, Offset);
			EXPECT_EQ(Invalid->GetState(), ERHIGPUReadbackState::Failed);
		}
	}
	TEST(FRHICommandListTests, BufferReadbackLockSurvivesCancellation)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Borrow", 4, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Request;
		EXPECT_FALSE(Request.Lock(4));
		Request.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		Context.BufferReadbacks.front()->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_TRUE(Request.IsReady()); EXPECT_FALSE(Request.Lock(8));
		const auto* Data = static_cast<const std::byte*>(Request.Lock(4)); ASSERT_TRUE(Data);
		Request.Cancel(); EXPECT_EQ(Data[2], std::byte{3}); EXPECT_FALSE(Request.Lock(4));
		Request.Unlock(); EXPECT_EQ(Request.GetDataSize(), 0u);
		EXPECT_EQ(Request.GetState(), ERHIGPUReadbackState::Canceled);
	}

	TEST(FRHICommandListTests, BufferReadbackWaitTargetsOneCopy)
	{
		FRecordingCommandContext Context;
		Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("WaitReadback", 8, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback First;
		FRHIGPUBufferReadback Second;
		EXPECT_FALSE(First.Wait(Commands));
		First.EnqueueCopy(Commands, Buffer, 4);
		Second.EnqueueCopy(Commands, Buffer, 4, 4);
		int Waits = 0;
		Context.OnWaitForBufferReadback = [&](RHIPrivate::FReadbackState& Request)
		{
			++Waits;
			ASSERT_EQ(Context.BufferReadbacks.size(), 2u);
			ASSERT_EQ(&Request, Context.BufferReadbacks.front().get());
			Request.Complete(MakeByteVector({1, 2, 3, 4}));
		};

		EXPECT_TRUE(First.Wait(Commands));
		EXPECT_TRUE(First.Wait(Commands));
		EXPECT_EQ(Second.GetState(), ERHIGPUReadbackState::Pending);
		Second.Cancel();
		EXPECT_FALSE(Second.Wait(Commands));
		EXPECT_EQ(Waits, 1);
	}

	TEST(FRHICommandListTests, ThreadedReadbackWaitReturnsOnPublicationBeforeQueuedFallback)
	{
		FRecordingCommandContext Context;
		Context.bCaptureBufferReadbacks = true;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("WaitReadback", 8, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Request;
		Request.EnqueueCopy(Commands, Buffer, 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		Executor.CreateFence().Wait();
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		const auto Pending = Context.BufferReadbacks.front();

		FThreadEvent ReleaseTail;
		FRHIThreadWork Tail;
		Tail.Execute = [&] { ReleaseTail.WaitFor(3.0); };
		const uint64 TailSerial = RHIThread.Enqueue(std::move(Tail));
		ASSERT_NE(TailSerial, 0u);
		bool bFallbackQueued = false;
		std::jthread Publisher([&] {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (Executor.GetLastSubmittedSerial() == TailSerial && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::yield();
			bFallbackQueued = Executor.GetLastSubmittedSerial() > TailSerial;
			Pending->Complete(MakeByteVector({1, 2, 3, 4}));
		});

		EXPECT_TRUE(Request.Wait(Commands));
		EXPECT_LT(Executor.GetCompletedSerial(), TailSerial);
		Publisher.join();
		EXPECT_TRUE(bFallbackQueued);

		int FallbackCalls = 0;
		Context.OnWaitForBufferReadback = [&](RHIPrivate::FReadbackState& State) {
			++FallbackCalls;
			// The first queued fallback must skip this new, as-yet unrecorded copy.
			EXPECT_EQ(Context.BufferReadbacks.size(), 2u);
			State.Complete(MakeByteVector({5, 6, 7, 8}));
		};
		Request.EnqueueCopy(Commands, Buffer, 4, 4);
		ReleaseTail.Trigger();
		EXPECT_TRUE(Request.Wait(Commands));
		Executor.CreateFence().Wait();
		EXPECT_EQ(FallbackCalls, 1);
	}

	TEST(FRHICommandListTests, ReusableReadbackWaitsForRetirementAndPreservesAnEarlierLock)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Reuse", 16, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Readback;
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		EXPECT_TRUE(Readback.IsInFlight());
		EXPECT_DEATH(Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4), "previous copy to retire");
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		Context.BufferReadbacks[0]->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_FALSE(Readback.IsInFlight());
		const auto* Old = static_cast<const std::byte*>(Readback.Lock(4)); ASSERT_TRUE(Old);
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4, 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Old[2], std::byte{3});
		Context.BufferReadbacks.back()->Complete(MakeByteVector({9, 8, 7, 6}));
		EXPECT_FALSE(Readback.Lock(4)); // Unlock still refers to the original borrow.
		Readback.Unlock();
		for (int Repeat = 0; Repeat < 2; ++Repeat) {
			const auto* Latest = static_cast<const std::byte*>(Readback.Lock(4)); ASSERT_TRUE(Latest);
			EXPECT_EQ(Latest[0], std::byte{9}); Readback.Unlock();
		}
		Readback.ResetReady(); EXPECT_FALSE(Readback.IsReady());
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Readback.Cancel(); EXPECT_TRUE(Readback.IsInFlight());
		EXPECT_DEATH(Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4), "previous copy to retire");
		Executor.Submit({}, ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({5, 5, 5, 5}));
		EXPECT_FALSE(Readback.IsInFlight()); EXPECT_EQ(Readback.GetState(), ERHIGPUReadbackState::Canceled);
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({6, 6, 6, 6}));
		EXPECT_TRUE(Readback.IsReady());
	}

	TEST(FRHICommandListTests, ReadbackStorageSurvivesFacadeDestructionAndAbandonedCommandsCanBeReused)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Lifetime", 16, 4, EBufferUsageFlags::SourceCopy));
		{
			FRHIGPUBufferReadback Local;
			Local.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
			Executor.Submit({}, ERHISubmitFlags::None);
		}
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		auto Pending = Context.BufferReadbacks.front();
		EXPECT_EQ(Pending->GetState(), ERHIGPUReadbackState::Canceled); EXPECT_TRUE(Pending->IsInFlight());
		Pending->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_FALSE(Pending->IsInFlight()); EXPECT_EQ(Pending->GetDataSize(), 0u);
		FRHIGPUBufferReadback Reusable;
		{ FRHICommandList Abandoned; Reusable.EnqueueCopy(Abandoned, Buffer, 4); }
		EXPECT_FALSE(Reusable.IsInFlight()); EXPECT_EQ(Reusable.GetState(), ERHIGPUReadbackState::Canceled);
		Reusable.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({8, 8, 8, 8}));
		EXPECT_TRUE(Reusable.IsReady());
	}

	TEST(FRHICommandListTests, TextureReadbackConsumesPixelsOnceAndDiscardsCanceledCopies)
	{
		FRecordingCommandContext Context; Context.bCaptureTextureReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Texture = MakeRefCount<FRHITexture>();
		auto Request = std::make_shared<FRHITextureReadback>();
		FByteBuffer Pixels = MakeByteVector({9});
		auto Enqueue = [&] {
			Executor.GetImmediateCommandList().EnqueueTextureReadback(Texture, 0, 0, Request);
			EXPECT_FALSE(Request->TakePixels(Pixels));
			Executor.Submit({}, ERHISubmitFlags::None);
		};
		Enqueue();
		ASSERT_EQ(Context.TextureReadbacks.size(), 1u);
		EXPECT_EQ(Pixels, MakeByteVector({9}));
		Context.TextureReadbacks.back()->Complete(MakeByteVector({1, 2, 3}));
		ASSERT_TRUE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		EXPECT_TRUE(Request->IsReady()); // Completion remains true after consuming the bytes.
		EXPECT_EQ(Request->GetDataSize(), 0u);
		EXPECT_FALSE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		Enqueue();
		Request->Cancel();
		EXPECT_TRUE(Request->IsInFlight());
		Context.TextureReadbacks.back()->Complete(MakeByteVector({4, 5, 6}));
		EXPECT_FALSE(Request->IsInFlight());
		EXPECT_FALSE(Request->TakePixels(Pixels));
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Canceled);
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		Enqueue();
		Context.TextureReadbacks.back()->Complete(MakeByteVector({7, 8}));
		ASSERT_TRUE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({7, 8}));
	}

	TEST(FRHICommandListTests, ThreadedImmediateOperationsStayOnRHIThread)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>();
		const std::array<uint8, 16> UniformData{1, 2, 3, 4};
		Durin::FByteBuffer Readback;

		Immediate.CreateUniformBufferRange(
			UniformData.data(), static_cast<uint32>(UniformData.size()));
		EXPECT_TRUE(Immediate.ReadTexture2D(
			Texture.GetReference(), 0, 0, Readback));
		Immediate.BlockUntilGPUIdle();

		EXPECT_EQ(Readback, MakeByteVector({7, 8, 9}));
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"ReadTexture2D", "BlockUntilGPUIdle"}));
		EXPECT_EQ(Context.OperationThreadRoles,
			(std::vector<bool>{true, true}));
	}

	TEST(FRHICommandListTests, EmptySubmitFlushFlagWaitsForOutstandingSerial)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		std::promise<void> ReleaseReplay;
		std::shared_future<void> ReplayGate = ReleaseReplay.get_future().share();
		std::atomic<bool> bReplayStarted = false;
		Executor.GetImmediateCommandList().EnqueueLambda(
			[ReplayGate, &bReplayStarted]() {
				bReplayStarted.store(true, std::memory_order_release);
				ReplayGate.wait();
			}, 0);
		const uint64 Serial = Executor.Submit({}, ERHISubmitFlags::None);
		while (!bReplayStarted.load(std::memory_order_acquire))
		{
			std::this_thread::yield();
		}

		auto Flush = std::async(std::launch::async, [&Executor]() {
			return Executor.Submit({}, ERHISubmitFlags::FlushRHIThread);
		});
		EXPECT_EQ(Flush.wait_for(std::chrono::milliseconds(0)),
			std::future_status::timeout);
		ReleaseReplay.set_value();
		EXPECT_EQ(Flush.get(), Serial);
		EXPECT_EQ(Executor.GetCompletedSerial(), Serial);
		EXPECT_EQ(Executor.GetStats().WaitCount, 1u);
	}

	TEST(FRHICommandListTests, OrderedEventsReleaseBatchesBeforeDeferredDeletion)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		bool bDestroyed = false;
		Context.ResourceDestroyed = &bDestroyed;
		TRefCountPtr<FTrackedRHIResource> Resource =
			MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = Resource, &Context]() {
				Context.Operations.emplace_back("Replay");
				EXPECT_NE(Owned.GetReference(), nullptr);
			}, 0);
		Resource = nullptr;

		const uint64 Serial = Executor.Submit({},
			ERHISubmitFlags::SubmitToGPU
				| ERHISubmitFlags::EndFrame
				| ERHISubmitFlags::DeleteResources);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"Replay", "SubmitToGPU", "EndFrame"}));
		EXPECT_TRUE(Context.ObservedResourceAliveAtSubmit);
		EXPECT_TRUE(Context.ObservedResourceAliveAtEndFrame);
		EXPECT_TRUE(bDestroyed);
		EXPECT_EQ(Executor.GetCompletedSerial(), Serial);
	}

	TEST(FRHICommandListTests, ExecutorStatsCoverBatchesAndPayloads)
	{
		FRHICommandListExecutor Executor;
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.EnqueueLambda([]() {});
		FRHICommandList Inserted;
		Inserted.EnqueueLambda([]() {});
		EXPECT_DEATH(Immediate.QueueCommandList(std::move(Inserted)), "Command list is not finished or is a render-pass child");
		Inserted.FinishRecording();
		Immediate.QueueCommandList(std::move(Inserted));
		Immediate.EnqueueLambda([]() {});

		Executor.Submit({}, ERHISubmitFlags::None);
		const FRHICommandListExecutorStats Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 3u);
		EXPECT_GT(Stats.RecordedPayloadBytes, 0u);
		EXPECT_EQ(Stats.SubmittedBatchCount, 3u);
		EXPECT_EQ(Stats.SubmissionGroupCount, 1u);
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
	}

	TEST(FRHICommandListTests,
		OwnedBufferAndTexturePayloadsContributeToQueuePeak)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);

		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(2048);
		Durin::FByteBuffer BufferSource(2048, std::byte{7});
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
			"PayloadAccountingTexture", 32, 32, EPixelFormat::RGBA8_UNORM);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(Desc);
		Durin::FByteBuffer TextureSource(32 * 32 * 4, std::byte{9});
		FUpdateTextureRegion2D Region(0, 0, 0, 0, 32, 32);

		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.WriteBuffer(
			Buffer.GetReference(), BufferSource.data(),
			static_cast<uint32>(BufferSource.size()), 0);
		Immediate.UpdateTexture2D(
			Texture.GetReference(), 0, 0, Region, 32 * 4,
			TextureSource);

		const auto Accepted = Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_TRUE(bool(Accepted));
		EXPECT_EQ(Accepted, 1u);
		Executor.CreateFence().Wait();
		const auto Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 2u);
		EXPECT_GE(Stats.PeakQueuePayloadBytes, BufferSource.size() + TextureSource.size());
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
		EXPECT_EQ(Context.ObservedBufferData, BufferSource);
		EXPECT_EQ(Context.ObservedTextureData, TextureSource);
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, SubmissionBeyondBatchBudgetPreservesRecordedOrder)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		std::vector<uint32> Executed;
		auto& Immediate = Executor.GetImmediateCommandList();
		for (uint32 Index = 0; Index < 64; ++Index)
		{
			Immediate.EnqueueLambda([&, Index] { Executed.push_back(Index * 2); });
			FRHICommandList Recorded;
			Recorded.EnqueueLambda([&, Index] { Executed.push_back(Index * 2 + 1); });
			Recorded.FinishRecording();
			Immediate.QueueCommandList(std::move(Recorded));
		}
		const auto Submission = Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_TRUE(bool(Submission));
		if (bool(Submission)) Executor.CreateFence(Submission).Wait();
		RHIThread.Stop();
		ASSERT_EQ(Executed.size(), 128u);
		for (uint32 Index = 0; Index < Executed.size(); ++Index)
			EXPECT_EQ(Executed[Index], Index);
	}

	TEST(FRHICommandListTests, SubmissionAfterThreadClosureIsFatal)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		Executor.GetImmediateCommandList().EnqueueLambda([] {});
		Thread.BeginDrain();
		EXPECT_DEATH(Executor.Submit({}, ERHISubmitFlags::None), "RHI thread is closed");
		Thread.Stop();
	}

	TEST(FRHICommandListTests,
		SynchronousOperationContinuesInline)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.ExecuteSynchronousOperation(false, [] {});

		bool bLaterWorkExecuted = false;
			Executor.ExecuteSynchronousOperation(false,
				[&bLaterWorkExecuted]() { bLaterWorkExecuted = true; });

		EXPECT_TRUE(bLaterWorkExecuted);
		EXPECT_EQ(Executor.GetStats().SynchronousOperationCount, 2u);
	}

	TEST(FRHICommandListTests,
		SynchronousOperationContinuesThreaded)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);

		Executor.ExecuteSynchronousOperation(false, [] {});
		bool bLaterWorkExecutedOnRHIThread = false;
			Executor.ExecuteSynchronousOperation(false,
				[&bLaterWorkExecutedOnRHIThread]() {
					bLaterWorkExecutedOnRHIThread = IsInRHIThread();
				});

		EXPECT_TRUE(bLaterWorkExecutedOnRHIThread);
		const FRHICommandListExecutorStats Stats = Executor.GetStats();
		EXPECT_EQ(Stats.SynchronousOperationCount, 2u);
		EXPECT_EQ(Stats.LastSubmittedSerial, Stats.CompletedSerial);

		Executor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, SynchronousOperationWaitsOnlyForItsSerialAndHonorsPrefixPolicy)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		for (const bool FlushPrefix : {false, true})
		{
			std::atomic<bool> PrefixRan = false;
			FThreadEvent Entered, ReleaseOperation, ReleaseLater;
			Executor.GetImmediateCommandList().EnqueueLambda([&] { PrefixRan = true; });
			auto Caller = std::async(std::launch::async, [&] {
				Executor.ExecuteSynchronousOperation(FlushPrefix, [&] {
					EXPECT_EQ(PrefixRan.load(), FlushPrefix);
					Entered.Trigger();
					ReleaseOperation.Wait();
				});
			});
			EXPECT_TRUE(Entered.WaitFor(5));
			FRHIThreadWork Later;
			Later.Execute = [&] { ReleaseLater.Wait(); };
			const auto LaterSerial = Thread.Enqueue(std::move(Later));
			ReleaseOperation.Trigger();
			EXPECT_EQ(Caller.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			EXPECT_LT(Executor.GetCompletedSerial(), LaterSerial);
			ReleaseLater.Trigger();
			Caller.get();
			const auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			EXPECT_EQ(Fence.GetTargetSerial(), FlushPrefix ? LaterSerial : LaterSerial + 1);
			Fence.Wait();
			EXPECT_TRUE(PrefixRan.load());
		}
	}

	TEST(FRHICommandListTests, SynchronousOperationPreservesTerminalExceptionsInline)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		EXPECT_THROW(Executor.ExecuteSynchronousOperation(false, [] {
			throw std::logic_error("invariant failure");
		}), std::logic_error);
		EXPECT_THROW(Executor.ExecuteSynchronousOperation(false, [] {
			throw 7;
		}), int);
	}

	TEST(FRHICommandListTests, RecordedPipelineRequestsRetainPrecacheIdentityAndResolveBeforeReplay)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		FPipelineCacheTestRHI RHI;
		FScopedDynamicRHI DynamicRHI(RHI);
		FThreadEvent Entered, Release;
		RHI.BeforeCreate = [&] { Entered.Trigger(); Release.Wait(); };
		auto VertexShader = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		auto FragmentShader = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 2);
		auto Declaration = MakeRefCount<FTestVertexDeclaration>();
		FGraphicsPipelineStateInitializer Graphics;
		Graphics.BoundShaders = {VertexShader, FragmentShader};
		Graphics.VertexDeclaration = Declaration;
		Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 3);
		FComputePipelineStateInitializer Compute;
		Compute.ComputeShader = Shader;
		EXPECT_DEATH(PipelineStateCache::PrecacheGraphicsPipelineState({}, "invalid"), "Graphics PSO needs");
		auto Precached = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "prewarm");
		EXPECT_TRUE(Precached);
		EXPECT_TRUE(Entered.WaitFor(5.0));
		auto EquivalentDeclaration = MakeRefCount<FTestVertexDeclaration>();
		auto Variant = Graphics;
		Variant.VertexDeclaration = EquivalentDeclaration;
		auto Equivalent = PipelineStateCache::PrecacheGraphicsPipelineState(Variant, "same native declaration");
		EXPECT_TRUE(Equivalent);
		EXPECT_NE(Equivalent, Precached);
		Variant = Graphics;
		{
			auto StateDesc = Variant.RasterizerState->GetInitializer();
			StateDesc.LineWidth = 0.0f;
			Variant.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState(Variant, "invalid fixed state"));
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
		auto ParallelPass = std::make_shared<FRHIParallelRenderPassInfo>(Pass, "PendingChildPipeline");
		{
			FRHICommandList::FChildren Children;
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(ParallelPass));
			SetGraphicsPipelineState(Child, Graphics, "draw");
			Child.Draw(FRHIDrawArguments{.VertexCount = 3});
			Child.FinishRecording();
			Commands.InsertParallelRenderPass(ParallelPass, std::move(Children));
		}
		std::weak_ptr<FGraphicsPipelineState> Identity;
		if (Precached) Identity = Precached;
		Precached = {};
		EXPECT_FALSE(Identity.expired());
		auto Hit = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, Graphics, "different name");
		EXPECT_TRUE(Hit);
		if (Hit) EXPECT_EQ(Hit, Identity.lock());
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		SetComputePipelineState(Commands, Compute, "cold dispatch");
		Commands.Dispatch(1, 1, 1);
		EXPECT_TRUE(Context.Operations.empty());
		Release.Trigger();
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw3", "EndRenderPass", "ComputePipelineState", "Dispatch"}));
		EXPECT_EQ(RHI.GraphicsCreations, 1u);
		EXPECT_EQ(RHI.ComputeCreations, 1u);
	}

	TEST(FRHICommandListTests, InitializerBindingRejectsIncompatiblePassBeforeAcquisition)
	{
		FRHICommandList Commands;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FGraphicsPipelineStateInitializer Graphics;
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		Graphics.RenderTargetLayout = Pass.RenderTargetLayout;
		Commands.BeginRenderPass(Pass, "Compatibility");
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.NumSamples = 4;
		EXPECT_DEATH(SetGraphicsPipelineState(Commands, Graphics), "color attachment mismatch");
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget = {.Format = EPixelFormat::RGBA16_FLOAT};
		EXPECT_DEATH(SetGraphicsPipelineState(Commands, Graphics), "color attachment mismatch");
		Commands.EndRenderPass();
	}

	TEST(FRHICommandListTests, AbsentSchedulerAllowsEmptyPrecacheButRequiredAcquisitionIsFatal)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		struct FResourceGuard { ~FResourceGuard() { RHIFlushDeferredResources(); } } ResourceGuard;
		FPipelineCacheTestRHI RHI;
		FScopedDynamicRHI DynamicRHI(RHI);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState({}, "unsupported"));
		EXPECT_DEATH(PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, {}, "unsupported"), "Required pipeline could not be acquired");
		EXPECT_EQ(RHI.GraphicsCreations, 0u);
		auto Graphics = GDynamicRHI->RHICreateGraphicsPipelineState("startup graphics", {});
		ASSERT_TRUE(Graphics);
		Commands.SetGraphicsPipelineState(*Graphics);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_DEATH(PipelineStateCache::GetAndOrCreateComputePipelineState(Commands, {}, "unsupported"), "Required pipeline could not be acquired");
		EXPECT_EQ(RHI.ComputeCreations, 0u);
		auto Compute = GDynamicRHI->RHICreateComputePipelineState("startup compute", {});
		ASSERT_TRUE(Compute);
		Commands.SetComputePipelineState(*Compute);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"PipelineState", "ComputePipelineState"}));
		EXPECT_EQ(RHI.GraphicsCreations, 1u);
		EXPECT_EQ(RHI.ComputeCreations, 1u);
		EXPECT_FALSE(PipelineStateCache::PrecacheComputePipelineState({}, "unsupported"));
	}

	TEST(FRHICommandListTests, PrecacheFailureIsAllowedButRequiredCompilationFailureIsFatal)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		FPipelineCacheTestRHI RHI;
		FScopedDynamicRHI Active(RHI);
		RHI.FailCompilation = true;
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 1);
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Precached = PipelineStateCache::PrecacheComputePipelineState(Initializer);
		ASSERT_TRUE(Precached);
		ASSERT_EQ(Precached->Wait(), ERHIPipelineState::Failed);
		EXPECT_FALSE(Precached->GetRHIPipeline());
		EXPECT_EQ(PipelineStateCache::PrecacheComputePipelineState(Initializer), Precached);
		// Required acquisition rejects a failed optional precache before recording.
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		EXPECT_DEATH(PipelineStateCache::GetAndOrCreateComputePipelineState(Commands, Initializer), "Required pipeline compilation failed");
	}

	TEST(FRHICommandListTests, FailedRequiredAcquisitionStopsReplayAtWaitCommand)
	{
		for (const bool Threaded : {false, true})
		{
			SCOPED_TRACE(Threaded);
			EXPECT_DEATH({
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
				require(InitializeTaskScheduler(1));
				FPipelineCacheTestRHI RHI;
				FScopedDynamicRHI Active(RHI);
				FThreadEvent Release;
				RHI.FailCompilation = true;
				RHI.BeforeCreate = [&] { Release.Wait(); };
				FRecordingCommandContext Context;
				FRHIThread Thread;
				if (Threaded) require(Thread.Start());
				auto Executor = Threaded ? std::make_unique<FRHICommandListExecutor>(Context, Thread)
					: std::make_unique<FRHICommandListExecutor>(Context);
				auto& Commands = Executor->GetImmediateCommandList();
				auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 1);
				FComputePipelineStateInitializer Initializer;
				Initializer.ComputeShader = Shader;
				auto Pipeline = PipelineStateCache::GetAndOrCreateComputePipelineState(Commands, Initializer);
				require(Pipeline && Pipeline->GetState() == ERHIPipelineState::Pending);
				Pipeline.reset();
				// Acquisition itself attached the dependency; no binding call is needed.
				Commands.EnqueueLambda([] { RHITerminateOnFailure("Test", "Replayed before required compilation"); });
				Release.Trigger();
				Executor->Submit({}, ERHISubmitFlags::None);
				(void)Executor->CreateFence().Wait();
			}, "Required pipeline compilation failed");
		}
	}

	TEST(FRHICommandListTests, PipelineDependenciesHaveNoPerListOrSubmissionCountLimit)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		for (const bool Threaded : {false, true})
			for (const bool Pending : {false, true})
				for (const bool Split : {false, true})
				{
					SCOPED_TRACE(Threaded);
					SCOPED_TRACE(Pending);
					SCOPED_TRACE(Split);
					FPipelineCacheTestRHI RHI;
					FScopedDynamicRHI Active(RHI);
					FThreadEvent Release;
					if (Pending) RHI.BeforeCreate = [&] { Release.Wait(); };
					FRecordingCommandContext Context;
					FRHIThread Thread;
					if (Threaded) ASSERT_TRUE(Thread.Start());
					auto Executor = Threaded ? std::make_unique<FRHICommandListExecutor>(Context, Thread)
						: std::make_unique<FRHICommandListExecutor>(Context);
					auto& Commands = Executor->GetImmediateCommandList();
					const uint32 ListCount = Split ? 2 : 1;
					for (uint32 ListIndex = 0; ListIndex < ListCount; ++ListIndex)
					{
						FRHICommandList List;
						List.SwitchPipeline(ERHIPipeline::Graphics);
						for (uint32 Index = 0; Index < 320 / ListCount; ++Index)
						{
							auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 1 + ListIndex * 320 + Index);
							FComputePipelineStateInitializer Initializer;
							Initializer.ComputeShader = Shader;
							auto Pipeline = PipelineStateCache::PrecacheComputePipelineState(Initializer);
							if (!Pending) EXPECT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
							List.SetComputePipelineState(PipelineStateCache::GetAndOrCreateComputePipelineState(List, Initializer));
						}
						List.FinishRecording();
						Commands.QueueCommandList(std::move(List));
					}
					if (!Threaded) Release.Trigger();
					const auto Submission = Executor->Submit({}, ERHISubmitFlags::None);
					EXPECT_TRUE(bool(Submission));
					auto Fence = Executor->CreateFence();
					if (Threaded && Pending) EXPECT_FALSE(Fence.IsComplete());
					Release.Trigger();
					Fence.Wait();
					EXPECT_TRUE(Fence.IsComplete());
					EXPECT_EQ(Context.Operations.size(), 320u);
					EXPECT_EQ(RHI.ComputeCreations, 320u);
					Executor.reset();
					if (Threaded) Thread.Stop();
				}
	}

	TEST(FRHICommandListTests, PendingPipelineDefersSuffixInsideSubmissionAndPreservesFifo)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		for (const bool bOrderedEvent : {false, true})
		{
			SCOPED_TRACE(bOrderedEvent);
			FThreadEvent Entered, Release, PrefixReplayed, LaterReplayed;
			FRHICapabilities Capabilities;
			Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
			FRHIPipelineCompileBackend Backend;
			Backend.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; };
			Backend.CreateCompute = [&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
				Entered.Trigger();
				Release.Wait();
				return MakeRefCount<FRHIComputePipelineState>();
			};
			FPipelineCacheTestRHI RHI(Capabilities, std::move(Backend));
			auto& Cache = *RHI.RHIGetPipelineStateCache();
			FScopedDynamicRHI Active(RHI);
			auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			auto Cached = Cache.GetCompute(Initializer, "prefix-dependency");
			ASSERT_TRUE(Cached);
			EXPECT_TRUE(Entered.WaitFor(5.0));
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Commands = Executor.GetImmediateCommandList();
			std::vector<int> Order;
			auto Owner = std::make_shared<int>(1);
			std::weak_ptr<int> Lifetime = Owner;
			Commands.BeginGPUSubmission({});
			Commands.EnqueueLambda([&, Owner] {
				EXPECT_EQ(Cached->Wait(), ERHIPipelineState::Pending);
				Order.push_back(*Owner);
				PrefixReplayed.Trigger();
			}, sizeof(int));
			Owner.reset();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Required = PipelineStateCache::GetAndOrCreateComputePipelineState(Commands, Initializer);
			EXPECT_EQ(Cached->GetPriority(), EPSOPrecachePriority::Highest);
			Commands.EnqueueLambda([&] {
				EXPECT_EQ(Required->GetState(), ERHIPipelineState::Ready);
				Order.push_back(2);
			});
			Commands.SetComputePipelineState(Required);
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			const auto Serial = Executor.Submit({}, bOrderedEvent ? ERHISubmitFlags::SubmitToGPU : ERHISubmitFlags::None);
			auto Fence = Executor.CreateFence(Serial);
			Commands.EnqueueLambda([&] { Order.push_back(3); LaterReplayed.Trigger(); });
			Executor.Submit({}, ERHISubmitFlags::None);
			auto Last = Executor.CreateFence();
			EXPECT_TRUE(PrefixReplayed.WaitFor(5.0));
			FThreadEvent IndependentRan;
			auto Independent = Tasks::Launch("Test.RHIThreadAvailableDuringCompilation", [&] {
				EXPECT_FALSE(IsExecutingRHICommands());
				IndependentRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(IndependentRan.WaitFor(5.0));
			EXPECT_FALSE(Fence.IsComplete());
			EXPECT_FALSE(LaterReplayed.IsTriggered());
			EXPECT_TRUE(Lifetime.expired());
			EXPECT_LT(Executor.GetCompletedSerial(), Serial);
			Release.Trigger();
			Last.Wait();
			EXPECT_TRUE(Fence.IsComplete());
			EXPECT_EQ(Order, std::vector<int>({1, 2, 3}));
			EXPECT_EQ(std::ranges::count(Context.Operations, "Dispatch"), 1);
			EXPECT_EQ(std::ranges::count(Context.Operations, "SubmitToGPU"), bOrderedEvent ? 1 : 0);
			EXPECT_TRUE(Lifetime.expired());
			Thread.Stop();
		}
	}

	TEST(FRHICommandListTests, LateRecordingsPublishDirectPipelineDependenciesBeforeReplay)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		for (const bool Child : {false, true})
		{
			SCOPED_TRACE(Child);
			FThreadEvent Entered, Release, Prefix, Independent;
			FPipelineCacheTestRHI RHI;
			FScopedDynamicRHI Active(RHI);
			RHI.BeforeCreate = [&] { Entered.Trigger(); Release.Wait(); };
			FGraphicsPipelineStateInitializer Graphics;
			auto Vertex = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
			auto Fragment = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 2);
			Graphics.BoundShaders = {Vertex, Fragment};
			auto Declaration = MakeRefCount<FTestVertexDeclaration>();
			Graphics.VertexDeclaration = Declaration;
			Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
			Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			auto Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics);
			ASSERT_TRUE(Pipeline);
			EXPECT_TRUE(Entered.WaitFor(5));
			FRecordingCommandContext Context;
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			Parent.EnqueueLambda([&] { Prefix.Trigger(); });
			FRHIRenderPassInfo Info;
			Info.RenderTargetLayout = Graphics.RenderTargetLayout;
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, "LatePSO");
			Tasks::FTaskEvent Publish("Test.PublishAfterSubmit");
			FRHISubCommandList* LateChild = nullptr;
			if (Child)
			{
				FRHICommandList::FChildren Children;
				LateChild = Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass)).get();
				Parent.InsertParallelRenderPass(Pass, std::move(Children));
			}
			else
			{
				Parent.QueueAsyncCommandList(Tasks::Launch("Test.LateFinite", [&] {
					FRHICommandList List;
					List.SwitchPipeline(ERHIPipeline::Graphics);
					List.BeginRenderPass(Info, "LatePSO");
					List.SetGraphicsPipelineState(Pipeline);
					List.EndRenderPass();
					List.FinishRecording();
					return List;
				}, Tasks::Prerequisites(Publish), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline));
			}
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			EXPECT_TRUE(Prefix.WaitFor(5));
			if (LateChild)
			{
				LateChild->SetGraphicsPipelineState(Pipeline);
				LateChild->FinishRecording();
			}
			Publish.Trigger();
			EXPECT_EQ(Pipeline->GetPriority(), EPSOPrecachePriority::Highest);
			auto Probe = Tasks::Launch("Test.LatePSOIndependent", [&] { Independent.Trigger(); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(Independent.WaitFor(5));
			EXPECT_FALSE(Fence.IsComplete());
			Release.Trigger();
			Fence.Wait();
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "EndRenderPass"}));
			Thread.Stop();
		}
	}

	TEST(FRHICommandListTests, SingleCachedGraphicsListClosesBeforeImmediateReplayWithoutBlockingTheRHIThread)
	{
		struct FResult final : IRHIPlatformCommandBatch {};
		struct FOwner final : FRecordingCommandContext, FPipelineCacheTestRHI
		{
			FThreadEvent Closing, Release;
			auto RHICanTranslatePrimary(const FRHIRenderPassInfo* Pass) const -> bool override { return Pass != nullptr; }
			auto RHIGetCommandContext(FRHIGetCommandContextArgs Args) noexcept -> std::unique_ptr<IRHICommandContext> override
			{
				EXPECT_TRUE(Args.bIndependent);
				EXPECT_EQ(Args.Pipeline, ERHIPipeline::Graphics);
				EXPECT_EQ(Args.Passes.size(), 1u);
				return std::make_unique<FRecordingCommandContext>();
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				EXPECT_TRUE(IsInWorkerThread());
				auto& Primary = static_cast<FRecordingCommandContext&>(*Args.Graphics);
				EXPECT_FALSE(Primary.bStorageAttached);
				EXPECT_EQ(Primary.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "EndRenderPass"}));
				Args.Graphics.reset();
				Closing.Trigger();
				EXPECT_TRUE(Release.WaitFor(5));
				return {.Graphics = std::make_unique<FResult>()};
			}
			auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch>) -> void override
			{
				EXPECT_TRUE(IsInRHIThread());
				Operations.emplace_back("Primary");
			}
		};
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		FOwner Owner;
		FScopedDynamicRHI Active(Owner);
		FGraphicsPipelineStateInitializer Graphics;
		auto Vertex = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		auto Fragment = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 2);
		Graphics.BoundShaders = {Vertex, Fragment};
		auto Declaration = MakeRefCount<FTestVertexDeclaration>();
		Graphics.VertexDeclaration = Declaration;
		Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		auto Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics);
		ASSERT_TRUE(Pipeline);
		ASSERT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Owner, Thread);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginGPUSubmission({});
		FRHICommandList List;
		List.SwitchPipeline(ERHIPipeline::Graphics);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
		List.BeginRenderPass(Pass, "Cached");
		List.SetGraphicsPipelineState(Pipeline);
		List.EndRenderPass();
		List.FinishRecording();
		Parent.QueueCommandList(std::move(List));
		Parent.EndGPUSubmission();
		auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(Owner.Closing.WaitFor(5));
		FThreadEvent Independent;
		auto Probe = Tasks::Launch("Test.RHIIndependent", [&] { Independent.Trigger(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(Independent.WaitFor(5));
		EXPECT_FALSE(Fence.IsComplete());
		Owner.Release.Trigger();
		Fence.Wait();
		EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"BeginSubmission", "Primary", "EndSubmission"}));
		Thread.Stop();
	}

	TEST(FRHICommandListTests, RecordedReadyPipelineReplaysAfterCacheShutdown)
	{
		GIsGameThreadIdInitialized = true;
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		FPipelineCacheTestRHI RHI;
		FScopedDynamicRHI Active(RHI);
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 1);
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Ready = PipelineStateCache::PrecacheComputePipelineState(Initializer);
		ASSERT_TRUE(Ready);
		ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
		const auto Outcome = Ready->GetStateObservation();
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		SetComputePipelineState(Commands, Initializer);
		Commands.Dispatch(1, 1, 1);
		Ready.reset();
		RHI.RHIGetPipelineStateCache()->Shutdown();
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch"}));
		EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
	}

	TEST(FRHICommandListTests, OldSubmittedSerialRemainsComplete)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.EnqueueLambda([] {});
		Executor.Submit({}, ERHISubmitFlags::None);
		auto Fence = Executor.CreateFence();
		for (uint32 Index = 0; Index < 4097; ++Index)
		{
			Commands.EnqueueLambda([] {});
			Executor.Submit({}, ERHISubmitFlags::None);
		}
		auto LateFence = Executor.CreateFence(Fence.GetTargetSerial());
		EXPECT_TRUE(LateFence.IsComplete());
		LateFence.Wait();
		EXPECT_TRUE(Fence.IsComplete());
	}

	TEST(FRHICommandListTests, ExitCompletesSubmittedDrawBeforeDeviceShutdown)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FCoreGuard { ~FCoreGuard() { ShutdownTaskScheduler(); RHIFlushDeferredResources(); } } CoreGuard;
		struct FExitTestRHI final : FPipelineCacheTestRHI
		{
			FRecordingCommandContext Context;
			std::function<void()> ObserveShutdown;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Context; }
			auto Shutdown() -> void override
			{
				ObserveShutdown();
				FPipelineCacheTestRHI::Shutdown();
			}
		};

		FThreadEvent Entered, Release;
		auto* Backend = new FExitTestRHI;
		Backend->BeforeCreate = [&] {
			Entered.Trigger();
			EXPECT_TRUE(Release.WaitFor(5.0));
		};
		ASSERT_TRUE(RHIInitWithBackendForTests(Backend, true, false, FRHIInitializationContext::Headless()));
		auto& Commands = FRHICommandListImmediate::Get();
		{
			auto Vertex = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
			auto Fragment = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 2);
			auto Declaration = MakeRefCount<FTestVertexDeclaration>();
			FGraphicsPipelineStateInitializer Graphics;
			Graphics.BoundShaders = {Vertex, Fragment};
			Graphics.VertexDeclaration = Declaration;
			Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
			Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
			Commands.BeginRenderPass(Pass, "ExitDraw");
			SetGraphicsPipelineState(Commands, Graphics);
			Commands.Draw(FRHIDrawArguments{.VertexCount = 3});
			Commands.EndRenderPass();
		}
		auto Fence = GCommandListExecutor.CreateFence(GCommandListExecutor.Submit({}, ERHISubmitFlags::None));
		EXPECT_TRUE(Entered.WaitFor(5.0));
		EXPECT_FALSE(Fence.IsComplete());
		auto Handle = GetRHIReleaseResourcesDelegate().AddLambda([&] { Release.Trigger(); });
		bool ShutdownObserved = false;
		Backend->ObserveShutdown = [&] {
			EXPECT_TRUE(Fence.IsComplete());
			EXPECT_EQ(std::ranges::count(Backend->Context.Operations, "Draw3"), 1);
			ShutdownObserved = true;
		};
		RHIExit();
		GetRHIReleaseResourcesDelegate().Remove(Handle);
		EXPECT_TRUE(ShutdownObserved);
	}

	TEST(FRHICommandListTests, FallibleOperationTerminatesOnThreadFailure)
	{
		EXPECT_DEATH(([] {
			FRecordingCommandContext Context;
			FRHIThread RHIThread;
			if (!RHIThread.Start()) std::exit(0);
			FRHICommandListExecutor Executor(Context, RHIThread);
			Executor.ExecuteSynchronousOperation(false, [] {
				throw std::logic_error("terminal creation failure");
			});
		}()), "");
	}

	TEST(FRHICommandListTests, EmptySubmitDoesNotCreateASerial)
	{
		FRHICommandListExecutor Executor;

		EXPECT_EQ(Executor.Submit({}, ERHISubmitFlags::None), 0u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
	}

	TEST(FRHICommandListTests,
		EmptySubmitAndFenceCaptureQueueAuthoritativeSerial)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FThreadEvent WorkStarted;
		FThreadEvent ReleaseWork;

		FRHIThreadWork LifecycleWork;
		LifecycleWork.Execute = [&]() {
			WorkStarted.Trigger();
			ReleaseWork.Wait();
		};
		const uint64 LifecycleSubmission =
			RHIThread.Enqueue(std::move(LifecycleWork));
		ASSERT_TRUE(bool(LifecycleSubmission));
		if (!WorkStarted.WaitFor(1.0))
		{
			ReleaseWork.Trigger();
			Executor.SetInlineMode();
			RHIThread.Stop();
			FAIL() << "lifecycle work did not start";
		}

		const uint64 EmptySubmission =
			Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(LifecycleSubmission, EmptySubmission);
		const FRHICommandListFence Fence = Executor.CreateFence();
		EXPECT_EQ(LifecycleSubmission, Fence.GetTargetSerial());

		ReleaseWork.Trigger();
		Fence.Wait();
		Executor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, ExecutorOwnsFrameNumberAcrossEmptyFrames)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);

		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		Executor.Submit({}, ERHISubmitFlags::BeginFrame);
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 0);
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);

		Executor.Submit({}, ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Executor.GetFrameNumber(), 1u);
		Executor.Submit({}, ERHISubmitFlags::BeginFrame | ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 1);
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);
	}

	TEST(FRHICommandListTests, FailedEndFrameDoesNotAdvanceFrameNumber)
	{
		FRecordingCommandContext Context;
		Context.bFailEndFrame = true;
		FRHICommandListExecutor Executor(Context);

		EXPECT_THROW(
			Executor.Submit({}, ERHISubmitFlags::EndFrame),
			std::runtime_error);
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
	}

	TEST(FRHICommandListTests, ClosedThreadedEndFrameIsFatal)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		RHIThread.BeginDrain();

		EXPECT_DEATH(Executor.Submit({}, ERHISubmitFlags::EndFrame), "RHI thread is closed");
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);

		Executor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, FrameNumberSurvivesExecutorModeTransitions)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.Submit({}, ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Executor.GetFrameNumber(), 1u);

		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		Executor.SetThreadedMode(RHIThread);
		Executor.Submit(
			{}, ERHISubmitFlags::BeginFrame | ERHISubmitFlags::EndFrame);
		Executor.CreateFence().Wait();
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 1);
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);

		Executor.SetInlineMode();
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, EmptyRegularListDoesNotCreateASerial)
	{
		FRHICommandListExecutor Executor;
		FRHICommandList Empty;
		Empty.FinishRecording();
		Executor.GetImmediateCommandList().QueueCommandList(
			std::move(Empty));

		EXPECT_EQ(Executor.Submit({}, ERHISubmitFlags::None), 0u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
	}

	TEST(FRHICommandListTests, GraphicsCommandsUseReplayContextInTimelineOrder)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetViewport(1, 2, 0, 3, 4, 1);
		Immediate.SetDepthBias(3, 4, 5);

		FRHICommandList Inserted;
		Inserted.SwitchPipeline(ERHIPipeline::Graphics);
		Inserted.SetScissor(2, 0, 8, 8);
		Inserted.SwitchPipeline(ERHIPipeline::None);
		Inserted.FinishRecording();
		Immediate.QueueCommandList(std::move(Inserted));
		Immediate.DrawIndexed(3, 0, 0);

		EXPECT_TRUE(Context.Operations.empty());
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{
				"Viewport1", "DepthBias3", "Scissor2", "Draw3"}));
	}

	TEST(FRHICommandListTests, AdditionalGraphicsListsAppendInArgumentOrder)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
		Executor.GetImmediateCommandList().SetViewport(0, 0, 0, 1, 1, 1);

		FRHICommandList First;
		First.SwitchPipeline(ERHIPipeline::Graphics);
		First.SetScissor(1, 0, 1, 1);
		First.FinishRecording();
		FRHICommandList Second;
		Second.SwitchPipeline(ERHIPipeline::Graphics);
		Second.DrawIndexed(2, 0, 0);
		Second.FinishRecording();

		Executor.Submit({&First, &Second}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"Viewport0", "Scissor1", "Draw2"}));
	}

	TEST(FRHICommandListTests, CompleteDrawArgumentsReplayWithoutLoss)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		const size_t BeforeNoOps = Immediate.GetNumRecordedCommands();
		const uint64 DrawsBeforeNoOps = Immediate.GetNumRecordedDrawCommands();
		Immediate.Draw({.VertexCount = 0, .InstanceCount = 4});
		Immediate.DrawIndexed({.IndexCount = 4, .InstanceCount = 0});
		EXPECT_EQ(Immediate.GetNumRecordedCommands(), BeforeNoOps);
		EXPECT_EQ(Immediate.GetNumRecordedDrawCommands(), DrawsBeforeNoOps);

		const FRHIDrawArguments DrawArguments{7, 3, 2, 5};
		const FRHIDrawIndexedArguments IndexedArguments{9, 4, 6, -2, 8};
		Immediate.Draw(DrawArguments);
		Immediate.DrawIndexed(IndexedArguments);
		EXPECT_EQ(Immediate.GetNumRecordedDrawCommands(), DrawsBeforeNoOps + 2);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Immediate.GetNumRecordedDrawCommands(), DrawsBeforeNoOps + 2);

		EXPECT_EQ(Context.ObservedDrawArguments, DrawArguments);
		EXPECT_EQ(Context.ObservedDrawIndexedArguments, IndexedArguments);
	}

	TEST(FRHICommandListTests, RecordedDrawCountMovesWithFiniteCommandList)
	{
		FRHICommandList Source;
		Source.SwitchPipeline(ERHIPipeline::Graphics);
		Source.Draw({.VertexCount = 3});
		Source.DrawIndexed({.IndexCount = 6, .InstanceCount = 2});
		EXPECT_EQ(Source.GetNumRecordedDrawCommands(), 2u);

		FRHICommandList Destination(std::move(Source));
		EXPECT_EQ(Destination.GetNumRecordedDrawCommands(), 2u);
		EXPECT_EQ(Source.GetNumRecordedDrawCommands(), 0u);
	}

	TEST(FRHICommandListTests, RepeatedBindingsOwnArenaSnapshots)
	{
		struct FContext final : FRecordingCommandContext
		{
			uint32 Calls = 0;
			FRHIResource* Expected = nullptr;
			void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>& Parameters) override
			{
				ASSERT_EQ(Parameters.size(), 2u);
				EXPECT_EQ(Parameters[0].Resource, Expected);
				EXPECT_EQ(Parameters[1].Resource, Expected);
				EXPECT_EQ(Parameters[1].BindingIndex, 1u);
				++Calls;
			}
		} Context;
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"RepeatedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		Context.Expected = Buffer.GetReference();
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FRHIShaderParameterResource Bindings[]{
			{.Resource = Context.Expected, .Size = 16},
			{.Resource = Context.Expected, .BindingIndex = 1, .Size = 16}};
		for (uint32 Index = 0; Index < 1024; ++Index)
			Commands.SetShaderParameters(Shader, Bindings);
		Bindings[0] = {};
		Bindings[1] = {};
		EXPECT_EQ(Buffer->GetRefCount(), 2049u);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Calls, 1024u);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, PartialBindingsRetainResolvedSlotsUntilStorageRetires)
	{
		FRecordingCommandContext Context;
		Context.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Context);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PartialBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		FRHIShaderParameterResource Bindings[]{
			{.Resource = Buffer.GetReference(), .Size = 16},
			{.BindingIndex = 3}};
		{
			FRHICommandList Discarded;
			Discarded.SwitchPipeline(ERHIPipeline::Graphics);
			Discarded.SetShaderParameters(Shader, Bindings);
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
		}
		EXPECT_EQ(Buffer->GetRefCount(), 1u);

		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.SetShaderParameters(Shader, Bindings);
		Commands.SetShaderParameters(Shader, std::span(Bindings).last(1));
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].BindingIndex, 3u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, nullptr);
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, VariablePayloadBytesAreChargedOnce)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Measure = [&](size_t Count) {
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			FRHIShaderParameterResource Bindings[2]{};
			uint32 Words[2]{};
			Commands.SetShaderParameters(Shader, std::span(Bindings).first(Count));
			Commands.PushConstants(EShaderStageFlags::Vertex, 0, static_cast<uint32>(Count * sizeof(uint32)), Words);
			Executor.Submit({}, ERHISubmitFlags::None);
			return Executor.GetStats().RecordedPayloadBytes;
		};
		EXPECT_EQ(Measure(2) - Measure(1), sizeof(FRHIShaderParameterResource) + sizeof(uint32));
	}

	TEST(FRHICommandListTests, PreparedTextureBindingsKeepDefaultTextureAndExplicitView)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"ShaderTexture", 4, 4, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
		auto View = MakeRefCount<FRHITextureView>(Texture.GetReference(),
			MakeDefaultTextureViewDesc(*Texture, ERHITextureViewUsage::Sampled));
		const FRHIShaderParameterResource Parameters[]{
			{.Resource = Texture.GetReference(), .Type = ERHIBindingType::Texture},
			{.Resource = View.GetReference(), .BindingIndex = 1, .Type = ERHIBindingType::Texture}};
		const auto Batch = FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters);
		ASSERT_TRUE(Batch);
		EXPECT_EQ(Batch->GetParameters()[0].Resource, Texture.GetReference());
		EXPECT_EQ(Batch->GetParameters()[1].Resource, View.GetReference());
	}

	TEST(FRHICommandListTests, PreparedParametersRetainCanonicalResourcesAcrossRepeatedReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PreparedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
			.Type = ERHIBindingType::UniformBufferDynamic, .Offset = 16, .Size = 32}};
		auto Batch = FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters);
		ASSERT_TRUE(Batch);
		ASSERT_EQ(Batch->GetParameters().size(), 1u);
		ASSERT_EQ(Batch->GetParameters()[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Batch->GetParameters()[0].Size, 32u);
		Parameters[0].Resource = nullptr;
		Parameters[0].Offset = 48;
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetPreparedShaderParameters(Batch);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].Offset, 16u);
		Immediate.SetPreparedShaderParameters(Batch);
		std::weak_ptr<const FRHIShaderParameterBatch> WeakBatch = Batch;
		Batch.reset();
		EXPECT_FALSE(WeakBatch.expired());
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_TRUE(WeakBatch.expired());
		RHIFlushDeferredResources();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Shader->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, PreparedParametersRejectMissingResourcesAndInvalidRanges)
	{
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"InvalidPreparedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = Buffer.GetReference(), .Type = ERHIBindingType::UniformBufferDynamic,
			.Offset = 48, .Size = 32}};
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
		Parameters[0].Offset = 0;
		Parameters[0].Resource = nullptr;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(nullptr, {}));
		Parameters[0].Resource = Buffer.GetReference();
		Parameters[0].Type = ERHIBindingType::Texture;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
	}

	TEST(FRHICommandListTests, GraphicsPayloadsAreOwnedUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("RecordedTexture", 1, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
		TRefCountPtr<FRHIBuffer> Buffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create(
				"RecordedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		TRefCountPtr<FRHIShader> Shader = MakeRefCount<FRHIShader>(
			FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		FGraphicsPipelineStateRHIRef PipelineState =
			MakeRefCount<FRHIGraphicsPipelineState>();

		FRHIRenderPassInfo PassInfo;
		PassInfo.ColorRenderTargets[0] = Texture.GetReference();
		PassInfo.ColorClearValues[0] = FClearValueBinding(1, 2, 3, 4);
		Durin::FByteBuffer PushBytes = MakeByteVector({1, 2, 3, 4});
		std::vector<FRHIShaderParameterResource> Parameters{
			{.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
				.ArrayElement = 0, .Type = ERHIBindingType::UniformBuffer,
				.Offset = 16, .Size = 32},
			{.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
				.ArrayElement = 1, .Type = ERHIBindingType::UniformBuffer,
				.Offset = 16, .Size = 32}};

		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetGraphicsPipelineState(*PipelineState);
		Immediate.BeginRenderPass(PassInfo, "OwnedPayloadPass");
		Immediate.PushConstants(
			EShaderStageFlags::Vertex, 4, static_cast<uint32>(PushBytes.size()), PushBytes.data());
		Immediate.SetShaderParameters(Shader.GetReference(), Parameters);
		Immediate.EndRenderPass();

		PassInfo.ColorRenderTargets[0] = nullptr;
		PassInfo.ColorClearValues[0] = FClearValueBinding(9, 9, 9, 9);
		std::fill(PushBytes.begin(), PushBytes.end(), std::byte{9});
		Parameters[0].Resource = nullptr;
		Parameters[0].BindingIndex = 99;
		EXPECT_GT(Texture->GetRefCount(), 1u);
		EXPECT_GT(Buffer->GetRefCount(), 1u);
		EXPECT_GT(Shader->GetRefCount(), 1u);
		EXPECT_GT(PipelineState->GetRefCount(), 1u);

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedColorTarget, Texture.GetReference());
		EXPECT_FALSE(Context.bHadExplicitColorView);
		EXPECT_EQ(Context.ObservedClearValue, (std::array<float, 4>{1, 2, 3, 4}));
		EXPECT_EQ(Context.ObservedPushConstants, MakeByteVector({1, 2, 3, 4}));
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 2u);
		EXPECT_EQ(Context.ObservedShader, Shader.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].BindingIndex, 2u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].ArrayElement, 0u);
		EXPECT_EQ(Context.ObservedShaderParameters[1].ArrayElement, 1u);
		RHIFlushDeferredResources();
		EXPECT_EQ(Texture->GetRefCount(), 1u);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Shader->GetRefCount(), 1u);
		EXPECT_EQ(PipelineState->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, FiniteTranslationOwnsOneEncoderPerActiveQueueAndClosesBeforeEnqueue)
	{
		struct FBatch final : IRHIPlatformCommandBatch {};
		struct FOwner final : FRecordingCommandContext, FIndirectTestRHI
		{
			FRHIQueueCapabilities Queues;
			std::vector<std::string> Log;
			auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override { return Queues; }
			auto RHIGetCommandContext(FRHIGetCommandContextArgs Args) noexcept -> std::unique_ptr<IRHICommandContext> override
			{
				Log.emplace_back(Args.Pipeline == ERHIPipeline::Graphics ? "graphics" : "async");
				auto Encoder = std::make_unique<FRecordingCommandContext>();
				Encoder->SecondaryQueue = SecondaryQueue;
				return Encoder;
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				Log.emplace_back("close");
				auto Close = [](std::unique_ptr<IRHICommandContext> Encoder, FRecordingCommandContext& Target) {
					auto& Context = static_cast<FRecordingCommandContext&>(*Encoder);
					EXPECT_FALSE(Context.bStorageAttached);
					Target.Operations = std::move(Context.Operations);
					return std::make_unique<FBatch>();
				};
				FRHIFinalizeContextsResult Result;
				Result.Graphics = Close(std::move(Args.Graphics), *this);
				if (Args.AsyncCompute)
					Result.AsyncCompute = Close(std::move(Args.AsyncCompute), static_cast<FRecordingCommandContext&>(*SecondaryQueue));
				return Result;
			}
			auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override
			{
				EXPECT_TRUE(Batch);
				Log.emplace_back("enqueue");
			}
		};

		for (bool bIndependent : {false, true})
		{
			SCOPED_TRACE(bIndependent);
			FOwner Graphics;
			FScopedDynamicRHI Scope(Graphics);
			Graphics.Queues.Compute = {bIndependent ? 1u : 0u};
			Graphics.Queues.bIndependentCompute = bIndependent;
			FRecordingCommandContext Compute;
			Graphics.SecondaryQueue = &Compute;
			FRHICommandListExecutor Executor(Graphics);
			FRHICommandList List;
			auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.SetViewport(Index, 0, 0, 16, 16, 1);
				List.SwitchPipeline(ERHIPipeline::AsyncCompute);
				List.SetComputePipelineState(*Pipeline);
				List.Dispatch(1, 1, 1);
			}
			List.FinishRecording();
			Executor.GetImmediateCommandList().QueueCommandList(std::move(List));
			Executor.Submit({}, ERHISubmitFlags::None);
			if (bIndependent)
			{
				EXPECT_EQ(Graphics.Log, (std::vector<std::string>{"graphics", "async", "close", "enqueue", "enqueue"}));
				EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{"Viewport0", "Viewport1"}));
				EXPECT_EQ(std::ranges::count(Compute.Operations, "Dispatch"), 2);
			}
			else
			{
				EXPECT_EQ(Graphics.Log, (std::vector<std::string>{"graphics", "close", "enqueue"}));
				EXPECT_EQ(std::ranges::count(Graphics.Operations, "Dispatch"), 2);
				EXPECT_TRUE(Compute.Operations.empty());
			}
		}
	}

	TEST(FRHICommandListTests, PipelineActivationRoutesDispatchAndRestoresGraphics)
	{
		class FQueueRHI final : public FIndirectTestRHI
		{
		public:
			FRHIQueueCapabilities Queues;
			auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override { return Queues; }
		} RHI;
		FScopedDynamicRHI Scope(RHI);
		RHI.Queues.Compute = {1};
		RHI.Queues.bIndependentCompute = true;
		FRecordingCommandContext Graphics, Async;
		Graphics.SecondaryQueue = &Async;
		Graphics.bRetainGPUStorage = Async.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Graphics);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
		auto Dispatch = [&](FRHIComputeCommandList& List) {
			List.SetComputePipelineState(*Pipeline);
			List.Dispatch(1, 1, 1);
		};

		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::Graphics), ERHIPipeline::None);
		Dispatch(Commands);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::AsyncCompute), ERHIPipeline::Graphics);
		Dispatch(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		Commands.Dispatch(2, 1, 1);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::None), ERHIPipeline::AsyncCompute);
		Commands.PollReadbacks();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Graphics.GPUStorage.size(), 2u);
		EXPECT_EQ(Graphics.GPUStorage, Async.GPUStorage);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginGPUSubmission({.Queue = RHI.Queues.Compute});
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::AsyncCompute);
		EXPECT_DEATH(Commands.SwitchPipeline(ERHIPipeline::Graphics), "submission queue");
		EXPECT_DEATH({
			FRHICommandList WrongQueue;
			WrongQueue.SwitchPipeline(ERHIPipeline::Graphics);
			WrongQueue.SetViewport(1, 0, 0, 16, 16, 1);
			WrongQueue.SwitchPipeline(ERHIPipeline::AsyncCompute);
			WrongQueue.FinishRecording();
			Commands.QueueCommandList(std::move(WrongQueue));
			Commands.EndGPUSubmission();
			Executor.Submit({}, ERHISubmitFlags::None);
		}, "submission queue");
		Dispatch(Commands);
		Commands.EndGPUSubmission();
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::Graphics);
		Commands.SetViewport(3, 0, 0, 16, 16, 1);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch", "Viewport3"}));
		EXPECT_EQ(Async.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch", "Dispatch",
			"BeginSubmission", "ComputePipelineState", "Dispatch", "EndSubmission"}));
		EXPECT_FALSE(Async.bStorageAttached);
	}

	TEST(FRHICommandListTests, AsyncComputeOnSharedQueueKeepsComputeOnlyCapabilities)
	{
		FIndirectTestRHI RHI;
		FScopedDynamicRHI Scope(RHI);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::AsyncCompute);
		auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
		Commands.SetComputePipelineState(*Pipeline);
		Commands.Dispatch(1, 1, 1);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::None), ERHIPipeline::AsyncCompute);
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::None);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch"}));
	}

	TEST(FRHICommandListTests, ComputePayloadsReplayInOrderAndRetainOwners)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		FComputePipelineStateRHIRef Pipeline =
			MakeRefCount<FRHIComputePipelineState>();
		FShaderRHIRef Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
			EShaderFrequency::Compute, FXxHash128{17, 0}));
		FBufferRHIRef Buffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("ComputeBuffer", 64, 4,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess));
		std::array<uint32, 1> Push{23};
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = Buffer.GetReference(), .SetIndex = 0, .BindingIndex = 0,
			.Type = ERHIBindingType::StorageBuffer, .Size = 64}};

		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetComputePipelineState(*Pipeline);
		Immediate.SetShaderParameters(Shader.GetReference(), Parameters);
		Immediate.PushConstants(EShaderStageFlags::Compute, 0, sizeof(Push), Push.data());
		Immediate.Dispatch(3, 2, 1);
		Parameters[0].Resource = nullptr;
		Push[0] = 99;
		EXPECT_GT(Pipeline->GetRefCount(), 1u);
		EXPECT_GT(Shader->GetRefCount(), 1u);
		EXPECT_GT(Buffer->GetRefCount(), 1u);

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"ComputePipelineState", "ShaderParameters",
				"PushConstants", "Dispatch"}));
		EXPECT_EQ(Context.ObservedDispatch,
			(std::optional<std::array<uint32, 3>>{{3, 2, 1}}));
		EXPECT_EQ(Context.ObservedPushConstants, MakeByteVector({23, 0, 0, 0}));
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource,
			Buffer.GetReference());
	}

	TEST(FRHICommandListTests, ComputePipelineKeysUseCanonicalLayoutIdentity)
	{
		FShaderRHIRef ComputeShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
			EShaderFrequency::Compute, FXxHash128{31, 7}));
		FComputePipelineStateInitializer First;
		First.ComputeShader = ComputeShader;
		First.PipelineLayout.BindingLayouts.resize(1);
		First.PipelineLayout.BindingLayouts[0].BindingLayouts = {
			{EShaderStageFlags::Compute, 3, ERHIBindingType::StorageImage},
			{EShaderStageFlags::Compute, 1, ERHIBindingType::StorageBuffer}};
		FComputePipelineStateInitializer Second = First;
		std::ranges::reverse(
			Second.PipelineLayout.BindingLayouts[0].BindingLayouts);
		std::expected<FComputePipelineStateKey, ERHIComputePipelineError> FirstKey;
		std::expected<FComputePipelineStateKey, ERHIComputePipelineError> SecondKey;
		ASSERT_TRUE((FirstKey = BuildComputePipelineStateKey(First, nullptr)))
			<< ToString(FirstKey.error());
		ASSERT_TRUE((SecondKey = BuildComputePipelineStateKey(Second, nullptr)))
			<< ToString(SecondKey.error());
		EXPECT_TRUE(First.IsValid());
		EXPECT_TRUE(Second.IsValid());
		EXPECT_EQ(First.PipelineLayout.BindingLayouts[0].BindingLayouts[0].Slot, 3u);
		EXPECT_EQ(*FirstKey, *SecondKey);
		EXPECT_EQ(FComputePipelineStateKeyHasher{}(*FirstKey),
			FComputePipelineStateKeyHasher{}(*SecondKey));

		FComputePipelineStateInitializer Invalid = First;
		Invalid.ComputeShader = nullptr;
		ASSERT_FALSE((FirstKey = BuildComputePipelineStateKey(
			Invalid, nullptr)));
		EXPECT_FALSE(Invalid.IsValid());
		Invalid = First;
		Invalid.PipelineLayout.BindingLayouts[0].BindingLayouts[0].StageFlags =
			EShaderStageFlags::Fragment;
		ASSERT_FALSE((FirstKey = BuildComputePipelineStateKey(
			Invalid, nullptr)));
		EXPECT_FALSE(Invalid.IsValid());
		Invalid = First;
		Invalid.PipelineLayout.PushConstantRanges = {
			{EShaderStageFlags::Compute, 0, 8},
			{EShaderStageFlags::Compute, 4, 8}};
		ASSERT_FALSE((FirstKey = BuildComputePipelineStateKey(
			Invalid, nullptr)));
		EXPECT_FALSE(Invalid.IsValid());
	}

	TEST(FRHICommandListTests, RejectsInvalidComputePipelineCombinations)
	{
#if DO_CHECK
		FComputePipelineStateRHIRef Pipeline =
			MakeRefCount<FRHIComputePipelineState>();
		EXPECT_DEATH(FRHICommandList().SetComputePipelineState(*Pipeline), "");
		FRHICommandList Compute;
		Compute.SwitchPipeline(ERHIPipeline::AsyncCompute);
		EXPECT_DEATH(Compute.Draw({.VertexCount = 1}), "");
		EXPECT_DEATH(Compute.Dispatch(0, 1, 1), "");
		FRHICommandList Graphics;
		Graphics.SwitchPipeline(ERHIPipeline::Graphics);
		Graphics.SetComputePipelineState(*Pipeline);
		Graphics.Dispatch(1, 1, 1);
		Graphics.BeginRenderPass({}, "ComputePlacement");
		EXPECT_DEATH(Graphics.Dispatch(1, 1, 1), "inside a render pass");
		EXPECT_DEATH(Graphics.SetComputePipelineState(*Pipeline), "inside a render pass");
		Graphics.EndRenderPass();
		EXPECT_DEATH(Graphics.SwitchPipeline(ERHIPipeline::All), "Only one pipeline");
		EXPECT_DEATH(Compute.BeginRenderPass({}, "Async"), "graphics pipeline");
#endif
	}

	TEST(FRHICommandListTests, ValidatesGraphicsPipelineAndRenderPassBalance)
	{
#if DO_CHECK
		FRHIRenderPassInfo PassInfo;
		EXPECT_DEATH(FRHICommandList().BeginRenderPass(PassInfo, "NoPipeline"), "");

		FRHICommandList Unbalanced;
		Unbalanced.SwitchPipeline(ERHIPipeline::Graphics);
		Unbalanced.BeginRenderPass(PassInfo, "Unbalanced");
		EXPECT_DEATH(Unbalanced.FinishRecording(), "");

		TRefCountPtr<FTestGPUTimingQuery> TimingQuery =
			MakeRefCount<FTestGPUTimingQuery>();
		FRHICommandList UnbalancedTiming;
		UnbalancedTiming.BeginGPUTimingQuery(TimingQuery);
		EXPECT_DEATH(UnbalancedTiming.FinishRecording(), "");
		EXPECT_DEATH(FRHICommandList().EndGPUTimingQuery(TimingQuery), "");
		EXPECT_DEATH(UnbalancedTiming.BeginGPUTimingQuery(TimingQuery), "");
		TRefCountPtr<FTestGPUTimingQuery> OtherTimingQuery =
			MakeRefCount<FTestGPUTimingQuery>();
		EXPECT_DEATH(UnbalancedTiming.EndGPUTimingQuery(OtherTimingQuery), "");
		EXPECT_DEATH(([] {
			FRHICommandList CrossedTiming;
			auto Outer = MakeRefCount<FTestGPUTimingQuery>();
			auto Inner = MakeRefCount<FTestGPUTimingQuery>();
			CrossedTiming.BeginGPUTimingQuery(Outer);
			CrossedTiming.BeginGPUTimingQuery(Inner);
			CrossedTiming.EndGPUTimingQuery(Outer);
		}()), "");
		EXPECT_DEATH(FRHICommandList().BeginGPUTimingQuery(TimingQuery), "");
		TRefCountPtr<FTestGPUTimingQuery> PendingTimingQuery =
			MakeRefCount<FTestGPUTimingQuery>();
		ASSERT_TRUE(PendingTimingQuery->TryReserveRecording());
		EXPECT_DEATH(FRHICommandList().BeginGPUTimingQuery(PendingTimingQuery), "");
		PendingTimingQuery->CancelRecording();

#else
		GTEST_SKIP() << "Ordinary check contracts are disabled in Shipping.";
#endif
	}

	TEST(FRHICommandListTests, DiagnosticRegionNamesAndDeepNestingDoNotRejectRecording)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
		const std::string LongName(1024, 'x');
		Immediate.BeginDiagnosticRegion(LongName);
		Immediate.BeginDiagnosticRegion({});
		for (uint32 Index = 0; Index < 80; ++Index) Immediate.BeginDiagnosticRegion("Deep");
		EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 82u);
		for (uint32 Index = 0; Index < 82; ++Index) Immediate.EndDiagnosticRegion();
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Operations.size(), 164u);
		EXPECT_EQ(Context.Operations[0], "BeginRegion:" + LongName);
		EXPECT_EQ(Context.Operations[1], "BeginRegion:Unnamed");
		EXPECT_EQ(FRHICommandListBase::GetInvalidDiagnosticRegionCount(), 0u);
	}

	TEST(FRHICommandListTests, DiagnosticRegionUnderflowAndUnclosedListsRecoverWithoutLeakingScopes)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
		auto& Immediate = Executor.GetImmediateCommandList();
		Immediate.EndDiagnosticRegion();
		EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 0u);
		EXPECT_EQ(Immediate.GetNumRecordedCommands(), 0u);
		Immediate.BeginDiagnosticRegion("Outer");
		FRHICommandList List;
		List.BeginDiagnosticRegion("Unclosed");
		List.FinishRecording();
		EXPECT_EQ(List.GetDiagnosticRegionDepth(), 0u);
		Immediate.QueueCommandList(std::move(List));
		Immediate.EndDiagnosticRegion();
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"BeginRegion:Outer", "BeginRegion:Unclosed", "EndRegion", "EndRegion"}));
		EXPECT_EQ(FRHICommandListBase::GetInvalidDiagnosticRegionCount(), 2u);
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
	}

	TEST(FRHICommandListTests, DiagnosticRegionsDoNotRelaxTimingSubmissionRules)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto Query = MakeRefCount<FTestGPUTimingQuery>();
		Immediate.BeginDiagnosticRegion("Outer");
		Immediate.BeginGPUTimingQuery(Query);
		EXPECT_FALSE(Immediate.CanDispatchToRHIThread());
		EXPECT_DEATH(Executor.Submit({}, ERHISubmitFlags::None), "InvalidCommandList");
		Immediate.EndGPUTimingQuery(Query);
		EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
		Immediate.EndDiagnosticRegion();
		Executor.Submit({}, ERHISubmitFlags::None);
	}

	TEST(FRHICommandListTests, DiagnosticRegionsCrossDispatchAndRenderPassBoundariesInlineAndThreaded)
	{
		for (bool Threaded : {false, true})
		{
			FRecordingCommandContext Context;
			FRHIThread Thread;
			if (Threaded) ASSERT_TRUE(Thread.Start());
			auto Executor = Threaded ? std::make_unique<FRHICommandListExecutor>(Context, Thread)
				: std::make_unique<FRHICommandListExecutor>(Context);
			auto& Immediate = Executor->GetImmediateCommandList();
			Immediate.SwitchPipeline(ERHIPipeline::Graphics);
			Immediate.BeginDiagnosticRegion("Outer");
			EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
			Executor->Submit({}, ERHISubmitFlags::SubmitToGPU);
			Immediate.BeginRenderPass({}, "Pass");
			Immediate.EndDiagnosticRegion();
			Immediate.BeginDiagnosticRegion("Inner");
			Immediate.EndRenderPass();
			Executor->Submit({}, ERHISubmitFlags::SubmitToGPU);
			Immediate.EndDiagnosticRegion();
			Executor->Submit({}, ERHISubmitFlags::None);
			(void)Executor->CreateFence().Wait();
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginRegion:Outer", "SubmitToGPU", "BeginRenderPass", "EndRegion",
				"BeginRegion:Inner", "EndRenderPass", "SubmitToGPU", "EndRegion"}));
		}
	}

	TEST(FRHICommandListTests, TransitionBatchesOwnDescriptorsAndResourcesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(64);
		FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
			"TransitionTexture", 16, 16, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(TextureDesc);
		std::array BufferTransitions{
			FRHIBufferTransition{Buffer.GetReference(), 8, 24,
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead}};
		std::array TextureTransitions{
			FRHITextureTransition{Texture.GetReference(),
				{ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}};
		const auto ExpectedBufferTransitions = BufferTransitions;
		const auto ExpectedTextureTransitions = TextureTransitions;

		FRHICommandList Commands;
		Commands.TransitionBuffers(BufferTransitions);
		Commands.TransitionTextures(TextureTransitions);
		Commands.FinishRecording();
		BufferTransitions[0].Offset = 40;
		TextureTransitions[0].RequiredAfter = ERHIAccess::TransferWrite;
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		EXPECT_EQ(Texture->GetRefCount(), 2u);

		Executor.Submit({&Commands}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"TransitionBuffers", "TransitionTextures"}));
		EXPECT_EQ(Context.ObservedBufferTransitions,
			(std::vector<FRHIBufferTransition>(ExpectedBufferTransitions.begin(), ExpectedBufferTransitions.end())));
		EXPECT_EQ(Context.ObservedTextureTransitions,
			(std::vector<FRHITextureTransition>(ExpectedTextureTransitions.begin(), ExpectedTextureTransitions.end())));
		EXPECT_GE(Executor.GetStats().RecordedPayloadBytes,
			sizeof(FRHIBufferTransition) + sizeof(FRHITextureTransition)
				+ sizeof(TRefCountPtr<FRHIBuffer>) + sizeof(TRefCountPtr<FRHITexture>));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Texture->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, SplitTransitionPairsReplayAndFallbackToFullBarrier)
	{
		struct FTransition final : FRHITransition
		{
			explicit FTransition(FRHITransitionDesc Desc)
				: FRHITransition(std::move(Desc)) {}
		};
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"SplitTexture", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		auto Transition = std::make_shared<FTransition>(FRHITransitionDesc{
			.Buffers = {FRHIBufferTransition::Whole(Buffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead)},
			.Textures = {{Texture.GetReference(), {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}}});
		std::weak_ptr<FRHITransition> Observer = Transition;
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.BeginTransition(Transition);
		Commands.EnqueueLambda([&Context] { Context.Operations.emplace_back("IndependentWork"); });
		Commands.EndTransition(Transition);
		Transition.reset();
		EXPECT_FALSE(Observer.expired());

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginTransition",
			"IndependentWork", "EndTransition", "TransitionBuffers", "TransitionTextures"}));
		EXPECT_TRUE(Observer.expired());
	}

	TEST(FRHICommandListTests, SplitTransitionRejectsUnpairedRecording)
	{
		struct FTransition final : FRHITransition
		{
			explicit FTransition(FRHIBuffer* Buffer) : FRHITransition(FRHITransitionDesc{
				.Buffers = {FRHIBufferTransition::Whole(Buffer,
					ERHIAccess::Discard, ERHIAccess::VertexBufferRead)}}) {}
		};
		auto Buffer = MakeRefCount<FTestBuffer>(32);
		auto Transition = std::make_shared<FTransition>(Buffer.GetReference());
		EXPECT_DEATH(FRHICommandList().EndTransition(Transition), "matching begin");
		EXPECT_DEATH({ FRHICommandList Commands; Commands.BeginTransition(Transition);
			Commands.BeginTransition(Transition); }, "same object twice");
		EXPECT_DEATH({ FRHICommandList Commands; Commands.BeginTransition(Transition);
			Commands.FinishRecording(); }, "open split transition");
		EXPECT_DEATH({ FRHICommandList Commands; Commands.BeginTransition(Transition);
			const std::array Full{FRHIBufferTransition::Whole(Buffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead)};
			Commands.TransitionBuffers(Full); }, "while its split transition is open");
	}

	TEST(FRHICommandListTests, DestroyingRecorderReleasesTransitionResources)
	{
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(32);
		{
			FRHICommandList Commands;
			const std::array Transitions{
				FRHIBufferTransition::Whole(Buffer.GetReference(),
					ERHIAccess::Discard, ERHIAccess::VertexBufferRead)};
			Commands.TransitionBuffers(Transitions);
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
		}
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, TransitionCommandsWorkWithoutAnActivePipeline)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(32);
		const std::array Transitions{
			FRHIBufferTransition::Whole(Buffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead)};

		Executor.GetImmediateCommandList().TransitionBuffers(Transitions);
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"TransitionBuffers"}));
		ASSERT_EQ(Context.OperationThreadRoles.size(), 1u);
		EXPECT_FALSE(Context.OperationThreadRoles[0]);
	}

	TEST(FRHICommandListTests, ThreadedTransitionReplayMatchesInlineOrder)
	{
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(32);
		const std::array Transitions{
			FRHIBufferTransition::Whole(Buffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead)};

		FRecordingCommandContext InlineContext;
		FRHICommandListExecutor InlineExecutor(InlineContext);
		InlineExecutor.GetImmediateCommandList().TransitionBuffers(Transitions);
		InlineExecutor.GetImmediateCommandList().EnqueueLambda(
			[&InlineContext]() { InlineContext.Operations.emplace_back("AfterTransition"); });
		InlineExecutor.Submit({}, ERHISubmitFlags::None);

		FRecordingCommandContext ThreadedContext;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor ThreadedExecutor(ThreadedContext, RHIThread);
		ThreadedExecutor.GetImmediateCommandList().TransitionBuffers(Transitions);
		ThreadedExecutor.GetImmediateCommandList().EnqueueLambda(
			[&ThreadedContext]() { ThreadedContext.Operations.emplace_back("AfterTransition"); });
		ThreadedExecutor.Submit({}, ERHISubmitFlags::None);
		ThreadedExecutor.CreateFence().Wait();

		EXPECT_EQ(InlineContext.Operations, ThreadedContext.Operations);
		ASSERT_EQ(ThreadedContext.OperationThreadRoles.size(), 1u);
		EXPECT_TRUE(ThreadedContext.OperationThreadRoles[0]);
		ThreadedExecutor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, CopyCommandsOwnBatchesAndReplayAllDirections)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FBufferRHIRef SourceBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopySource", 256, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef DestinationBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopyDestination", 256, 4, EBufferUsageFlags::DestinationCopy));
		FTextureRHIRef SourceTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("TextureSource", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::SourceCopy));
		FTextureRHIRef DestinationTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("TextureDestination", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy));
		std::array BufferRegions{FRHIBufferCopyRegion{0, 32, 32}};
		std::array BufferTextureRegions{FRHIBufferTextureCopyRegion{
			.BufferOffset = 0,
			.TextureExtent = {4, 4, 1}}};
		std::array TextureRegions{FRHITextureCopyRegion{.Extent = {4, 4, 1}}};

		FRHICommandList Commands;
		Commands.CopyBuffer(SourceBuffer, DestinationBuffer, BufferRegions);
		Commands.CopyBufferToTexture(SourceBuffer, DestinationTexture, BufferTextureRegions);
		Commands.CopyTextureToBuffer(SourceTexture, DestinationBuffer, BufferTextureRegions);
		Commands.CopyTexture(SourceTexture, DestinationTexture, TextureRegions);
		Commands.FinishRecording();
		BufferRegions[0].Size = 1;
		BufferTextureRegions[0].TextureExtent.Width = 1;
		TextureRegions[0].Extent.Width = 1;
		EXPECT_GT(SourceBuffer->GetRefCount(), 1u);
		EXPECT_GT(DestinationTexture->GetRefCount(), 1u);

		Executor.Submit({&Commands}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"CopyBuffer", "CopyBufferToTexture", "CopyTextureToBuffer", "CopyTexture"}));
		EXPECT_EQ(Context.ObservedBufferCopyRegions,
			(std::vector<FRHIBufferCopyRegion>{{0, 32, 32}}));
		ASSERT_EQ(Context.ObservedBufferTextureCopyRegions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTextureCopyRegions[0].TextureExtent.Width, 4u);
		ASSERT_EQ(Context.ObservedTextureCopyRegions.size(), 1u);
		EXPECT_EQ(Context.ObservedTextureCopyRegions[0].Extent.Width, 4u);
		EXPECT_GE(Executor.GetStats().RecordedPayloadBytes,
			sizeof(FRHIBufferCopyRegion) + 2 * sizeof(FRHIBufferTextureCopyRegion)
				+ sizeof(FRHITextureCopyRegion));
	}

	TEST(FRHICommandListTests, SerialFallbackRestoresParentPipelineWithoutAnExtraBatch)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		FRHICommandList Compute;
		Compute.SwitchPipeline(ERHIPipeline::AsyncCompute);
		Compute.FinishRecording();
		Parent.QueueCommandList(std::move(Compute));
		EXPECT_EQ(Parent.GetNumRecordedCommands(), 0u);
		Parent.SetViewport(3, 0, 0, 16, 16, 1);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport3"}));
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 3u);
	}

	TEST(FRHICommandListTests, OrdinaryPrimaryJobsCloseBeforeSerialBoundaries)
	{
		struct FResult final : IRHIPlatformCommandBatch
		{
			std::vector<uint64> Offsets;
		};
		struct FOwner final : FRecordingCommandContext, FIndirectTestRHI
		{
			struct FPrimary final : FRecordingCommandContext
			{
				std::unique_ptr<FResult> Result = std::make_unique<FResult>();
				auto RHICopyBuffer(FRHIBuffer*, FRHIBuffer*, std::span<const FRHIBufferCopyRegion> Regions) -> void override
				{
					Result->Offsets.push_back(Regions.front().DestinationOffset);
				}
			};
			uint32 Acquired = 0;
			FThreadEvent SecondFinished;
			bool bExpectOverlap = false;
			bool bSupported = true;
			auto RHICanTranslatePrimary(const FRHIRenderPassInfo* Pass) const -> bool override
			{
				return bSupported && !Pass;
			}
			auto RHIGetCommandContext(FRHIGetCommandContextArgs Args) noexcept -> std::unique_ptr<IRHICommandContext> override
			{
				if (!Args.bIndependent) return {};
				EXPECT_TRUE(Args.Passes.empty());
				++Acquired;
				return std::make_unique<FPrimary>();
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				auto& Primary = static_cast<FPrimary&>(*Args.Graphics);
				EXPECT_FALSE(Primary.bStorageAttached);
				auto Result = std::move(Primary.Result);
				Args.Graphics.reset();
				if (Result->Offsets.front()) SecondFinished.Trigger();
				else if (bExpectOverlap) EXPECT_TRUE(SecondFinished.WaitFor(5));
				return {.Graphics = std::move(Result)};
			}
			auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override
			{
				const auto& Offsets = static_cast<FResult&>(*Batch).Offsets;
				EXPECT_EQ(Offsets.size(), bExpectOverlap ? 1u : 2u);
				for (auto Offset : Offsets) Operations.push_back(std::to_string(Offset));
			}
		};
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } Stop;
		FBufferRHIRef Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Source", 64, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Destination", 64, 4, EBufferUsageFlags::DestinationCopy));
		struct FCase { int32 Budget; bool bSupported = true; };
		for (const auto& Case : {FCase{-1}, FCase{1}, FCase{2}, FCase{0}, FCase{DefaultMaxCommandsPerTranslate},
			FCase{-1, false}})
		{
			SCOPED_TRACE(Case.Budget);
			FOwner Owner;
			Owner.bExpectOverlap = Case.Budget == -1 || Case.Budget == 1;
			FScopedTranslateBudget Budget(Case.Budget);
			std::thread::id Threads[2];
			Budget.Probe.OnPrimary = [&](size_t Index) {
				ASSERT_LT(Index, 2u);
				Threads[Index] = std::this_thread::get_id();
			};
			Owner.bSupported = Case.bSupported;
			FScopedDynamicRHI Active(Owner);
			FRecordingCommandContext Compute;
			Owner.SecondaryQueue = &Compute;
			FRHICommandListExecutor Executor(Owner);
			auto& Parent = Executor.GetImmediateCommandList();
			auto Record = [&](uint64 Offset) {
				FRHICommandList List;
				List.CopyBuffer(Source, Destination, std::array{FRHIBufferCopyRegion{0, Offset, 16}});
				List.FinishRecording();
				EXPECT_EQ(List.GetNumRecordedCommands(), 1u);
				return List;
			};
			const auto Signal = Parent.BeginGPUSubmission({});
			Parent.EndGPUSubmission();
			Parent.QueueCommandList(Record(0));
			Parent.QueueAsyncCommandList(Tasks::MakeCompletedTask(Record(16)));
			FRHICommandList Serial;
			Serial.EnqueueLambda([&] { Owner.Operations.emplace_back("Serial"); });
			Serial.BeginGPUSubmission({.Queue = {1}, .Waits = {Signal}});
			Serial.EndGPUSubmission();
			Serial.FinishRecording();
			Parent.QueueCommandList(std::move(Serial));
			Executor.Submit({}, ERHISubmitFlags::SubmitToGPU);
			if (Owner.bSupported && !Owner.bExpectOverlap)
			{
				EXPECT_NE(Threads[0], std::thread::id{});
				EXPECT_EQ(Threads[0], Threads[1]);
			}
			EXPECT_EQ(Owner.Operations, (std::vector<std::string>{
				"BeginSubmission", "EndSubmission",
				Owner.bSupported ? "0" : "CopyBuffer", Owner.bSupported ? "16" : "CopyBuffer", "Serial", "SubmitToGPU"}));
			EXPECT_EQ(Compute.Operations, (std::vector<std::string>{"BeginSubmission", "EndSubmission"}));
			ASSERT_EQ(Compute.SubmissionWaits.size(), 1u);
			EXPECT_EQ(Compute.SubmissionWaits.front(), Signal);
			EXPECT_EQ(Owner.Acquired, !Owner.bSupported ? 0u : Owner.bExpectOverlap ? 2u : 1u);
		}
	}

	TEST(FRHICommandListTests, ThreadedCopyReplayMatchesInlineOrder)
	{
		FBufferRHIRef Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Source", 64, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Destination", 64, 4, EBufferUsageFlags::DestinationCopy));
		const std::array Regions{FRHIBufferCopyRegion{0, 16, 16}};

		FRecordingCommandContext InlineContext;
		FRHICommandListExecutor InlineExecutor(InlineContext);
		InlineExecutor.GetImmediateCommandList().CopyBuffer(Source, Destination, Regions);
		InlineExecutor.Submit({}, ERHISubmitFlags::None);

		FRecordingCommandContext ThreadedContext;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor ThreadedExecutor(ThreadedContext, RHIThread);
		ThreadedExecutor.GetImmediateCommandList().CopyBuffer(Source, Destination, Regions);
		ThreadedExecutor.Submit({}, ERHISubmitFlags::None);
		ThreadedExecutor.CreateFence().Wait();
		EXPECT_EQ(InlineContext.Operations, ThreadedContext.Operations);
		ASSERT_EQ(ThreadedContext.OperationThreadRoles.size(), 1u);
		EXPECT_TRUE(ThreadedContext.OperationThreadRoles[0]);
		ThreadedExecutor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, RejectsMalformedAndInPassTransitionBatches)
	{
#if DO_CHECK
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(32);
		const std::array ValidTransitions{
			FRHIBufferTransition::Whole(Buffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead)};
		const std::array InvalidTransitions{
			FRHIBufferTransition{nullptr, 0, 16,
				ERHIAccess::Discard, ERHIAccess::VertexBufferRead}};
		EXPECT_DEATH(FRHICommandList().TransitionBuffers(InvalidTransitions), "");

		FRHICommandList InPass;
		InPass.SwitchPipeline(ERHIPipeline::Graphics);
		InPass.BeginRenderPass(FRHIRenderPassInfo{}, "TransitionOrdering");
		EXPECT_DEATH(InPass.TransitionBuffers(ValidTransitions), "");
		InPass.TransitionBuffers(std::span<const FRHIBufferTransition>{});
		InPass.EndRenderPass();
#else
		GTEST_SKIP() << "Ordinary check contracts are disabled in Shipping.";
#endif
	}

	TEST(FRHICommandListTests, RejectsInPassCopiesAndIgnoresEmptyBatches)
	{
		FBufferRHIRef Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Source", 32, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Destination", 32, 4, EBufferUsageFlags::DestinationCopy));
		FRHICommandList Empty;
		Empty.CopyBuffer(nullptr, nullptr, {});
		EXPECT_EQ(Empty.GetNumRecordedCommands(), 0u);
#if DO_CHECK
		FRHICommandList InPass;
		InPass.SwitchPipeline(ERHIPipeline::Graphics);
		InPass.BeginRenderPass(FRHIRenderPassInfo{}, "CopyOrdering");
		const std::array Regions{FRHIBufferCopyRegion{0, 16, 16}};
		EXPECT_DEATH(InPass.CopyBuffer(Source, Destination, Regions), "");
		InPass.CopyBuffer(nullptr, nullptr, {});
		InPass.EndRenderPass();
#endif
	}

	TEST(FRHICommandListTests, BufferUploadsOwnSourceBytesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(16);
		std::array<std::byte, 4> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};

		FRHICommandList Commands;
		Commands.WriteBuffer(Buffer.GetReference(), Source.data(), Source.size(), 5);
		Commands.FinishRecording();
		std::fill(Source.begin(), Source.end(), std::byte{9});
		Executor.Submit({&Commands}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedBuffer, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedBufferOffset, 5u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({1, 2, 3, 4}));
	}

	TEST(FRHICommandListTests, BufferWritesLeaveConsumerTransitionsToCaller)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4,
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy});
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.WriteBuffer(Buffer, 4, MakeByteVector({1, 2, 3, 4}));
		EXPECT_EQ(Commands.GetNumRecordedCommands(), 1u);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_TRUE(Context.ObservedBufferTransitions.empty());

		const std::array Transitions{FRHIBufferTransition{
			Buffer, 4, 4, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead}};
		Commands.TransitionBuffers(Transitions);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedBufferTransitions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTransitions[0].ExpectedBefore, ERHIAccess::TransferWrite);
		EXPECT_EQ(Context.ObservedBufferTransitions[0].RequiredAfter, ERHIAccess::VertexBufferRead);
	}

	TEST(FRHICommandListTests, StructuredBuffersUseNativeOperationsAndUniformSidecars)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource
			| EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy});
		EXPECT_EQ(Buffer->GetResourceType(), ERHIResourceType::Buffer);
		EXPECT_FALSE(IsUniformBufferResource(Buffer));
		const FRHIBufferViewDesc Desc{0, 16, ERHIBufferViewType::StructuredStorage};
		ASSERT_TRUE(ValidateBufferViewDesc(Buffer, Desc));
		auto View = MakeRefCount<FRHIBufferView>(Buffer, Desc);
		auto Uniform = Commands.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::SingleDraw, FByteBuffer(16));
		std::array<FRHIResource*, 1> Sidecars{View.GetReference()};
		Commands.UpdateUniformBuffer(Uniform, FByteBuffer(16), Sidecars);
		Commands.WriteBuffer(Buffer, 4, MakeByteVector({1, 2, 3, 4}));
		EXPECT_DEATH_IF_SUPPORTED(Commands.WriteBuffer(Buffer, 14, FByteBuffer(4)), "");
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBuffer, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedBufferOffset, 4u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({1, 2, 3, 4}));
		ASSERT_EQ(Uniform->GetPendingReferences().size(), 1u);
		EXPECT_EQ(Uniform->GetPendingReferences()[0].GetReference(), View.GetReference());
		static_assert(!std::is_base_of_v<FRHIBuffer, FRHIUniformBuffer>);
	}

	TEST(FRHICommandListTests, BufferPartialUploadsFollowReplayOrderAcrossLists)
	{
		for (const bool bThreaded : {false, true})
		{
			SCOPED_TRACE(bThreaded);
			FRecordingCommandContext Context;
			FRHIThread Thread;
			if (bThreaded) ASSERT_TRUE(Thread.Start());
			auto Executor = bThreaded
				? std::make_unique<FRHICommandListExecutor>(Context, Thread)
				: std::make_unique<FRHICommandListExecutor>(Context);
			auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{8, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy});
			auto Source = MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8});
			Executor->GetImmediateCommandList().WriteBuffer(Buffer, 0, Source);
			std::fill(Source.begin(), Source.end(), std::byte{0});
			std::vector<FByteBuffer> Observed;
			auto Observe = [Buffer, &Observed]() {
				const auto Bytes = Buffer->Contents;
				Observed.emplace_back(Bytes.begin(), Bytes.end());
			};
			Executor->GetImmediateCommandList().EnqueueLambda(Observe, 0);
			FRHICommandList First;
			FRHICommandList Second;
			auto Patch = MakeByteVector({9});
			First.WriteBuffer(Buffer, 0, Patch);
			First.EnqueueLambda(Observe, 0);
			Patch[0] = std::byte{8};
			Second.WriteBuffer(Buffer, 1, Patch);
			Second.EnqueueLambda(Observe, 0);
			Patch[0] = std::byte{0};
			First.FinishRecording();
			Second.FinishRecording();
			Executor->Submit({&Second, &First}, ERHISubmitFlags::None);
			(void)Executor->CreateFence().Wait();
			ASSERT_EQ(Observed.size(), 3u);
			const std::array Expected{
				MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8}),
				MakeByteVector({1, 8, 3, 4, 5, 6, 7, 8}),
				MakeByteVector({9, 8, 3, 4, 5, 6, 7, 8})};
			for (size_t Index = 0; Index < Observed.size(); ++Index)
			{
				EXPECT_EQ(Observed[Index], Expected[Index]);
			}
		}
	}

	TEST(FRHICommandListTests, UniformUpdatesFollowSubmissionOrderAcrossLists)
	{
		for (const bool bThreaded : {false, true})
		{
			SCOPED_TRACE(bThreaded);
			FRecordingCommandContext Context;
			FRHIThread Thread;
			if (bThreaded) ASSERT_TRUE(Thread.Start());
			auto Executor = bThreaded
				? std::make_unique<FRHICommandListExecutor>(Context, Thread)
				: std::make_unique<FRHICommandListExecutor>(Context);
			TRefCountPtr<FRHIUniformBuffer> Buffer;
			{
				FRHICommandList Creator;
				Buffer = Creator.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame,
					FByteBuffer(16, std::byte{1}));
			}
			std::vector<std::byte> Observed;
			auto Observe = [Buffer, &Observed] { Observed.push_back(Buffer->GetPendingData()->GetData()[0]); };
			Executor->GetImmediateCommandList().EnqueueLambda(Observe, 0);
			FRHICommandList First, Second;
			FByteBuffer Source(16, std::byte{2});
			First.UpdateUniformBuffer(Buffer, Source);
			First.EnqueueLambda(Observe, 0);
			std::fill(Source.begin(), Source.end(), std::byte{3});
			Second.UpdateUniformBuffer(Buffer, Source);
			Second.EnqueueLambda(Observe, 0);
			std::fill(Source.begin(), Source.end(), std::byte{0});
			First.FinishRecording();
			Second.FinishRecording();
			Executor->Submit({&Second, &First}, ERHISubmitFlags::None);
			(void)Executor->CreateFence().Wait();
			EXPECT_EQ(Observed, (std::vector<std::byte>{std::byte{1}, std::byte{3}, std::byte{2}}));
		}
	}

	TEST(FRHICommandListTests, UniformUpdatesCopyBytesAndRetainTheirOwnResourceReferences)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		TRefCountPtr<FRHIBuffer> ReferenceA = new FTestBuffer(16);
		TRefCountPtr<FRHIBuffer> ReferenceB = new FTestBuffer(16);
		std::array<FRHIResource*, 1> References{ReferenceA.GetReference()};
		FByteBuffer Data(16, std::byte{1});
		auto Created = Commands.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::MultiFrame, Data, References);
		ASSERT_TRUE(Created);
		auto Buffer = std::move(Created);
		struct FObservedUniform
		{
			std::shared_ptr<const FRHIBufferUploadData> Data;
			std::vector<TRefCountPtr<FRHIResource>> References;
		};
		std::vector<FObservedUniform> Versions;
		auto Observe = [Buffer, &Versions]() {
			Versions.push_back({Buffer->GetPendingData(),
				{Buffer->GetPendingReferences().begin(), Buffer->GetPendingReferences().end()}});
		};
		Commands.EnqueueLambda(Observe, 0);
		References[0] = ReferenceB;
		std::fill(Data.begin(), Data.end(), std::byte{2});
		Commands.UpdateUniformBuffer(Buffer, Data, References);
		References[0] = nullptr;
		std::fill(Data.begin(), Data.end(), std::byte{0});
		Commands.EnqueueLambda(Observe, 0);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Versions.size(), 2u);
		EXPECT_EQ(Versions[0].Data->GetData()[0], std::byte{1});
		EXPECT_EQ(Versions[1].Data->GetData()[0], std::byte{2});
		ASSERT_EQ(Versions[0].References.size(), 1u);
		ASSERT_EQ(Versions[1].References.size(), 1u);
		EXPECT_EQ(Versions[0].References[0].GetReference(), ReferenceA.GetReference());
		EXPECT_EQ(Versions[1].References[0].GetReference(), ReferenceB.GetReference());
		EXPECT_EQ(ReferenceA->GetRefCount(), 2u);
		Versions[0] = {};
		EXPECT_EQ(ReferenceA->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, UniformResourceMembersResolveCurrentValuesAndRecordedBindingsRemainOwned)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		const auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 1);
		const auto A = MakeRefCount<FRHISampler>();
		const auto B = MakeRefCount<FRHISampler>();
		std::array<FRHIResource*, 1> References{A.GetReference()};
		const FRHIUniformBufferLayout Layout{16, {{ERHIBindingType::Sampler}}};
		const auto Uniform = Commands.CreateUniformBuffer(Layout, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16), References);
		const FRHIShaderParameterResource Parameter{.Resource = Uniform.GetReference(), .Type = ERHIBindingType::Sampler, .ResourceIndex = 0};
		Commands.SetShaderParameters(Shader, std::span(&Parameter, 1));
		References[0] = B.GetReference();
		Commands.UpdateUniformBuffer(Uniform, FByteBuffer(16), References);
		ASSERT_EQ(Uniform->GetResourceTable()[0].GetReference(), B.GetReference());
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, A.GetReference());
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.SetShaderParameters(Shader, std::span(&Parameter, 1));
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, B.GetReference());
		EXPECT_EQ(Uniform->GetLayout(), Layout);
	}
	TEST(FRHICommandListTests, GraphicsDrawsApplyShaderOwnedStaticSlotsForEachRecordingList)
	{
		struct FObservation
		{
			FRHIShader* Shader;
			FRHIResource* Buffer;
			uint32 Set, Storage, OffsetBinding, Start, End, UseStatic;
			bool operator==(const FObservation&) const = default;
		};
		struct FContext final : FRecordingCommandContext
		{
			std::vector<FObservation> Observations;
			void RHISetShaderParameters(FRHIShader* Shader, const std::span<const FRHIShaderParameterResource>& P) override
			{
				ASSERT_EQ(P.size(), 2u);
				ASSERT_EQ(P[0].Type, ERHIBindingType::StorageBuffer);
				ASSERT_EQ(P[1].Type, ERHIBindingType::UniformBuffer);
				ASSERT_EQ(P[0].SetIndex, P[1].SetIndex);
				auto* Uniform = static_cast<FRHIUniformBuffer*>(P[1].Resource);
				std::array<uint32, 4> Payload;
				std::memcpy(Payload.data(), Uniform->GetPendingData()->GetData().data(), sizeof(Payload));
				Observations.push_back({Shader, P[0].Resource, P[0].SetIndex, P[0].BindingIndex, P[1].BindingIndex,
					P[0].Offset + Payload[0], P[0].Offset + P[0].Size, Payload[1]});
			}
		} Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		const auto MakeShader = [](EShaderFrequency Stage, uint32 Set, uint32 Id, uint32 Offset) {
			auto Code = std::make_shared<FShaderCode>();
			Code->Reflection.ResourceBindings = {{.Name = "GPUSceneInstanceIds", .SetIndex = Set, .BindingIndex = Id, .Type = ERHIBindingType::StorageBuffer},
				{.Name = "InstanceCullingDrawOffset", .SetIndex = Set, .BindingIndex = Offset, .Type = ERHIBindingType::UniformBuffer}};
			Code->Reflection.StaticSlotLayoutId = FRHIShaderStaticSlotLayout::ExpectedIdForReflection(Code->Reflection);
			auto Desc = FRHIShaderCreateDesc::Create("StaticSlot", Stage, {}, {});
			Desc.CodeOwner = Code;
			return MakeRefCount<FRHIShader>(Desc);
		};
		const auto A = MakeShader(EShaderFrequency::Vertex, 1, 3, 5);
		const auto B = MakeShader(EShaderFrequency::Fragment, 2, 7, 9);
		auto Plain = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 1);
		auto PipelineA = MakeRefCount<FRHIGraphicsPipelineState>(A, Plain);
		auto PipelineB = MakeRefCount<FRHIGraphicsPipelineState>(nullptr, B);
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{96, 4, EBufferUsageFlags::StructuredBuffer});
		const auto Uniform = [&](uint32 Start) {
			auto View = MakeRefCount<FRHIBufferView>(Buffer, FRHIBufferViewDesc{Start, 16, ERHIBufferViewType::StructuredStorage});
			std::array<FRHIResource*, 1> Refs{View.GetReference()};
			return Commands.CreateUniformBuffer(FRHIUniformBufferLayout::InstanceCulling(), ERHIBufferLifetimeUsage::SingleFrame, {}, Refs);
		};
		auto First = Uniform(8), Second = Uniform(32);
		constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
		const auto Draw = [](FRHICommandList& List, uint32 Offset) {
			List.SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot::InstanceCulling, Offset);
			List.Draw({.VertexCount = 3});
		};
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginRenderPass({}, "StaticSlots");
		Commands.SetStaticUniformBuffer(Slot, First);
		Commands.SetGraphicsPipelineState(*PipelineA);
		ASSERT_EQ(A->GetStaticSlotLayout().ExpectedLayoutId, First->GetStaticLayoutId());
		ASSERT_EQ(B->GetStaticSlotLayout().ExpectedLayoutId, First->GetStaticLayoutId());
		auto WrongLayout = First->GetLayout();
		WrongLayout.Resources.push_back({ERHIBindingType::StorageBuffer, INDEX_NONE_U32, "ExtraIds"});
		std::array<FRHIResource*, 2> WrongRefs{First->GetResourceTable()[0], Second->GetResourceTable()[0]};
		auto Wrong = Commands.CreateUniformBuffer(WrongLayout, ERHIBufferLifetimeUsage::SingleFrame, {}, WrongRefs);
		ASSERT_NE(Wrong->GetStaticLayoutId(), First->GetStaticLayoutId());
		Commands.SetStaticUniformBuffer(Slot, Wrong);
		const auto Diagnostic = std::format("InstanceCulling static slot layout mismatch: expected {:#018x}, actual {:#018x}",
			First->GetStaticLayoutId(), Wrong->GetStaticLayoutId());
		EXPECT_DEATH(Draw(Commands, 0), Diagnostic);
		Commands.SetStaticUniformBuffer(Slot, First);
		Draw(Commands, 0); Draw(Commands, 4); Draw(Commands, 0);
		Commands.SetGraphicsPipelineState(*PipelineB);
		Draw(Commands, 4);
		Commands.SetStaticUniformBuffer(Slot, Second);
		Commands.Draw({.VertexCount = 3});
		Commands.SetGraphicsPipelineState(*PipelineA);
		Draw(Commands, 4);
		FRHICommandList::FChildren Children;
		auto& Left = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Commands.GetActiveRenderPass()));
		auto& Right = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Commands.GetActiveRenderPass()));
		auto Worker = std::async(std::launch::async, [&] {
			Left.SetGraphicsPipelineState(*PipelineB);
			Left.SetStaticUniformBuffer(Slot, First);
			Draw(Left, 8);
			Left.FinishRecording();
		});
		Right.SetGraphicsPipelineState(*PipelineA);
		Right.SetStaticUniformBuffer(Slot, Second);
		Draw(Right, 12);
		Right.FinishRecording();
		Worker.get();
		Commands.ExecuteRenderPassChildren(std::move(Children));
		Commands.SetGraphicsPipelineState(*PipelineB);
		Commands.Draw({.VertexCount = 3});
		EXPECT_FALSE(Commands.SetStaticUniformBufferNativeView(Slot, {Buffer, 2, 4}));
		EXPECT_FALSE(Commands.SetStaticUniformBufferNativeView(Slot, {Buffer, 92, 8}));
		ASSERT_TRUE(Commands.SetStaticUniformBufferNativeView(Slot, {Buffer, 16, 32}));
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Executor.Submit({}, ERHISubmitFlags::None);
		Commands.BeginRenderPass({}, "ContinuedStaticSlots");
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Executor.Submit({}, ERHISubmitFlags::None);
		Commands.SwitchPipeline(ERHIPipeline::None);
		EXPECT_FALSE(Commands.GetStaticUniformBuffer(Slot).NativeOwner);
		EXPECT_FALSE(Commands.GetStaticUniformBuffer(Slot).Uniform);
		const std::vector<FObservation> Expected{
			{A,Buffer,1,3,5,8,24,1}, {A,Buffer,1,3,5,12,24,1}, {A,Buffer,1,3,5,8,24,1},
			{B,Buffer,2,7,9,12,24,1}, {B,Buffer,2,7,9,32,48,1}, {A,Buffer,1,3,5,36,48,1},
			{B,Buffer,2,7,9,16,24,1}, {A,Buffer,1,3,5,44,48,1}, {B,Buffer,2,7,9,36,48,1},
			{B,Buffer,2,7,9,16,48,0}, {B,Buffer,2,7,9,16,48,0}};
		EXPECT_EQ(Context.Observations, Expected);
	}

	TEST(FRHICommandListTests, ResourceOnlyUniformUpdatesPreservePreparedViews)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Storage = MakeRefCount<FTestBuffer>(FRHIBufferDesc{64, 4, EBufferUsageFlags::StructuredBuffer});
		auto First = MakeRefCount<FRHIBufferView>(Storage, FRHIBufferViewDesc{4, 16, ERHIBufferViewType::StructuredStorage});
		auto Second = MakeRefCount<FRHIBufferView>(Storage, FRHIBufferViewDesc{32, 20, ERHIBufferViewType::StructuredStorage});
		std::array<FRHIResource*, 1> References{First.GetReference()};
		auto Uniform = Commands.CreateUniformBuffer({0, {{ERHIBindingType::StorageBuffer}}},
			ERHIBufferLifetimeUsage::SingleFrame, {}, References);
		ASSERT_TRUE(Uniform);
		EXPECT_FALSE(Uniform->GetPendingData());
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		FRHIShaderUniformBufferBinding Binding{{{0, 1, 3, ERHIBindingType::StorageBuffer}}};
		auto Before = Binding.Prepare(Shader, Uniform);
		ASSERT_TRUE(Before);
		References[0] = Second.GetReference();
		Commands.UpdateUniformBuffer(Uniform, {}, References);
		auto After = Binding.Prepare(Shader, Uniform);
		ASSERT_TRUE(After);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_FALSE(Uniform->GetPendingData());
		EXPECT_EQ(Before->GetParameters().front().Resource, First.GetReference());
		EXPECT_EQ(After->GetParameters().front().Resource, Second.GetReference());
	}

	TEST(FRHICommandListTests, TypedUniformMembersAllowAcyclicUniformReferences)
	{
		FRHICommandList Commands;
		const auto Leaf = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16));
		std::array<FRHIResource*, 1> References{Leaf.GetReference()};
		const FRHIUniformBufferLayout Layout{16, {{ERHIBindingType::UniformBufferDynamic}}};
		const auto Parent = Commands.CreateUniformBuffer(Layout, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16), References);
		ASSERT_EQ(Parent->GetResourceTable()[0].GetReference(), Leaf.GetReference());
		References[0] = Parent.GetReference();
		EXPECT_DEATH_IF_SUPPORTED(Commands.UpdateUniformBuffer(Parent, FByteBuffer(16), References), "");
		References[0] = Leaf.GetReference();
		EXPECT_DEATH_IF_SUPPORTED(Commands.CreateUniformBuffer({16, {{ERHIBindingType::Sampler}}},
			ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16), References), "");
	}
	TEST(FRHICommandListTests, UniformValidationAndNativeViewsDoNotRecordCommands)
	{
		FRHICommandList Commands;
		const FByteBuffer Data(16);
		const FRHIUniformBufferLayout Layout{16};
		auto Created = Commands.CreateUniformBuffer(Layout,
			ERHIBufferLifetimeUsage::SingleDraw, Data);
		ASSERT_TRUE(Created);
		auto Buffer = std::move(Created);
		EXPECT_DEATH_IF_SUPPORTED(Commands.CreateUniformBuffer(Layout,
			static_cast<ERHIBufferLifetimeUsage>(255), Data), "");
		EXPECT_DEATH_IF_SUPPORTED(Commands.CreateUniformBuffer(Layout,
			ERHIBufferLifetimeUsage::MultiFrame, FByteView(Data.data(), 8)), "");
		EXPECT_DEATH_IF_SUPPORTED(Commands.UpdateUniformBuffer(Buffer, FByteView(Data.data(), 8)), "");
		std::array<FRHIResource*, 1> CyclicReferences{Buffer.GetReference()};
		EXPECT_DEATH_IF_SUPPORTED(Commands.UpdateUniformBuffer(Buffer, Data, CyclicReferences), "");
		EXPECT_EQ(Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		EXPECT_EQ(Buffer->GetLayout().ConstantBufferSize, 16u);
		auto Storage = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4, EBufferUsageFlags::StructuredBuffer});
		EXPECT_DEATH_IF_SUPPORTED(Commands.WriteBuffer(Storage, UINT32_MAX, Data), "");
		EXPECT_FALSE(ValidateBufferViewDesc(Storage, {UINT64_MAX, 16, ERHIBufferViewType::StructuredStorage}).has_value());
		auto View = MakeRefCount<FRHIBufferView>(Storage, FRHIBufferViewDesc{0, 16, ERHIBufferViewType::StructuredStorage});
		ASSERT_TRUE(View);
		Storage = nullptr;
		EXPECT_EQ(View->GetBuffer()->GetSize(), 16u);
		EXPECT_EQ(Commands.GetNumRecordedCommands(), 0u);
	}

	TEST(FRHICommandListTests, PreparedDeferredViewsValidateBindingKindsAndDynamicRanges)
	{
		FRHICommandList Commands;
		auto Uniform = Commands.CreateUniformBuffer({32},
			ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(32));
		ASSERT_TRUE(Uniform);
		const auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		FRHIShaderParameterResource Parameter{.Resource = Uniform.GetReference(),
			.Type = ERHIBindingType::UniformBufferDynamic, .Offset = 16, .Size = 16};
		auto Batch = FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1});
		ASSERT_TRUE(Batch);
		EXPECT_EQ(Batch->GetParameters()[0].Resource->GetResourceType(), ERHIResourceType::UniformBuffer);
		Parameter.Offset = 4;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter.Offset = 32;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter = Batch->GetParameters()[0];
		Parameter.Type = ERHIBindingType::StorageBuffer;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter = {.Resource = Uniform.GetReference(), .Type = ERHIBindingType::StorageBuffer, .Size = 16};
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		EXPECT_EQ(Commands.GetNumRecordedCommands(), 0u);
	}

	TEST(FRHICommandListTests, DeferredCanceledUpdatesReleaseBytesWithoutChangingContents)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		const FByteBuffer Initial(16, std::byte{1});
		auto Created = Commands.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::MultiFrame, Initial);
		ASSERT_TRUE(Created);
		auto Buffer = std::move(Created);
		const uint64 Before = GetBufferUploadStats().LiveBytes;
		{
			FRHICommandList Canceled;
			Canceled.UpdateUniformBuffer(Buffer, FByteBuffer(16, std::byte{2}));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 16);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
		Commands.EnqueueLambda([Buffer]() {
			EXPECT_EQ(Buffer->GetPendingData()->GetData()[0], std::byte{1});
		}, 0);
		Executor.Submit({}, ERHISubmitFlags::None);
	}

	TEST(FRHICommandListTests, BufferUploadsOwnOnlyPatchBytesAndCancellationDoesNotWrite)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		constexpr uint32 Size = 64;
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{Size, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy});
		FRHICommandList Second;
		{
			FRHICommandList Canceled;
			Canceled.WriteBuffer(Buffer, 0, FByteBuffer(Size, std::byte{7}));
			Second.WriteBuffer(Buffer, 0, MakeByteVector({1}));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Size + 1);
			EXPECT_EQ(Second.GetNumRecordedCommands(), 1u);
			EXPECT_EQ(Buffer->Contents, FByteBuffer(Size));
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 1);
		Second.FinishRecording();
		Executor.Submit({&Second}, ERHISubmitFlags::None);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
		EXPECT_EQ(Buffer->Contents[0], std::byte{1});
		EXPECT_EQ(Buffer->Contents[1], std::byte{0});
	}

	TEST(FRHICommandListTests, SharedUploadDataChargesCapacityUntilLastCommandIsCanceled)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		{
			FByteBuffer Source;
			Source.reserve(4096);
			Source.resize(4, std::byte{7});
			const auto Capacity = Source.capacity();
			const auto* Address = Source.data();
			auto Owned = FRHIBufferUploadData::Take(std::move(Source));
			ASSERT_TRUE(Owned);
			EXPECT_EQ(Owned->GetData().data(), Address);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
			FRHICommandList First;
			First.WriteBuffer(Buffer, 0, Owned);
			{
				FRHICommandList Second;
				Second.WriteBuffer(Buffer, 4, Owned);
				Owned.reset();
				EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
			}
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, IntermediateUploadRetainsDestinationButReleasesSourceEvenOnLaterFailure)
	{
		struct FContext final : FRecordingCommandContext
		{
			std::shared_ptr<void> Current, Submitted;
			void RHISetReplayStorageOwner(std::shared_ptr<void> Owner) override { Current = std::move(Owner); }
			void RHIWriteBuffer(FRHIBuffer*, uint32, FByteView) override { Submitted = Current; }
		};
		for (bool Fail : {false, true})
		{
			FContext Context;
			FRHICommandListExecutor Executor(Context);
			auto Buffer = MakeRefCount<FTestBuffer>(16);
			auto Upload = FRHIBufferUploadData::Take(MakeByteVector({1, 2, 3, 4}));
			std::weak_ptr<const FRHIBufferUploadData> Source = Upload;
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.WriteBuffer(Buffer, 0, std::move(Upload));
			if (Fail)
			{
				Commands.EnqueueLambda([] { throw std::runtime_error("after upload"); });
				EXPECT_THROW(Executor.Submit({}, ERHISubmitFlags::None), std::runtime_error);
			}
			else Executor.Submit({}, ERHISubmitFlags::None);
			EXPECT_FALSE(Context.Current);
			EXPECT_TRUE(Source.expired());
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			Context.Submitted.reset();
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
		}
	}

	TEST(FRHICommandListTests, NativeBuffersDoNotRetainCpuUploadContents)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		constexpr uint32 Size = 64;
		const FByteBuffer Bytes(Size);
		const auto Native = MakeRefCount<FTestBuffer>(Size);
		{
			FRHICommandList First, Second;
			First.WriteBuffer(Native, 0, Bytes);
			Second.WriteBuffer(Native, 0, Bytes);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 2ull * Size);
			EXPECT_EQ(First.GetNumRecordedCommands(), 1u);
			EXPECT_EQ(Second.GetNumRecordedCommands(), 1u);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, ConcurrentUploadSourcesAccountForAllOwners)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const FByteBuffer Source(64, std::byte{3});
		std::vector<std::future<std::shared_ptr<const FRHIBufferUploadData>>> Futures;
		for (int Index = 0; Index < 16; ++Index)
			Futures.push_back(std::async(std::launch::async, [&] { return FRHIBufferUploadData::Copy(Source); }));
		std::vector<std::shared_ptr<const FRHIBufferUploadData>> Owners;
		for (auto& Future : Futures) Owners.push_back(Future.get());
		EXPECT_EQ(Owners.size(), 16u);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Source.size() * Owners.size());
		Owners.clear();
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, WriteBufferViewOwnsSourceBytesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(16);
		std::array<std::byte, 4> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};

		FRHICommandList Commands;
		Commands.WriteBuffer(Buffer.GetReference(), 5, Source);
		Commands.FinishRecording();
		std::fill(Source.begin(), Source.end(), std::byte{9});
		Executor.Submit({&Commands}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations.back(), "WriteBuffer");
		EXPECT_EQ(Context.ObservedBuffer, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedBufferOffset, 5u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({1, 2, 3, 4}));
	}

	TEST(FRHICommandListTests, WritesAndTextureUpdatesAccountForRetainedBytes)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const FByteBuffer Bytes(16);
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		const auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"AccountingTexture", 2, 2, EPixelFormat::RGBA8_UNORM));
		{
			FRHICommandList Commands;
			Commands.WriteBuffer(Buffer, 0, Bytes);
			Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 2, 2}, 8, Bytes);
			EXPECT_EQ(Commands.GetNumRecordedCommands(), 2u);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 2 * Bytes.size());
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, TextureUploadsOwnPackedSourceBytesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
			"UploadTexture", 2, 2, EPixelFormat::RGBA8_UNORM);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(Desc);
		const auto SourceInitial = MakeByteVector({
			1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
		auto Source = SourceInitial;
		FUpdateTextureRegion2D Region(0, 0, 0, 0, 2, 2);

		Executor.GetImmediateCommandList().UpdateTexture2D(
			Texture.GetReference(), 0, 0, Region, 8, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedTextureData, SourceInitial);
	}

	TEST(FRHICommandListTests, VolumeUploadsOwnPackedSourceBytesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create3D("VolumeUpload")
			.SetExtent(2, 2).SetDepth(2).SetFormat(EPixelFormat::R8_UNORM);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(Desc);
		auto Source = MakeByteVector({
			90, 91, 1, 2, 92, 93, 3, 4, 94, 95, 96, 97,
			80, 81, 5, 6, 82, 83, 7, 8, 84, 85, 86, 87});
		const FUpdateTextureRegion3D Region(0, 0, 0, 2, 0, 0, 2, 2, 2);
		Executor.GetImmediateCommandList().UpdateTexture3D(
			Texture, 0, Region, 4, 12, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedTextureData, MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8}));
	}

	TEST(FRHICommandListTests, PackedTexturePayloadRetainsItsAllocationUntilReplay)
	{
		for (const bool bVolume : {false, true})
		{
			SCOPED_TRACE(bVolume);
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context);
			auto Desc = bVolume
				? FRHITextureCreateDesc::Create3D("PackedVolume").SetExtent(2, 2).SetDepth(2)
				: FRHITextureCreateDesc::Create2D("PackedImage", 2, 2, EPixelFormat::R8_UNORM);
			Desc.SetFormat(EPixelFormat::R8_UNORM);
			auto Texture = MakeRefCount<FRHITexture>(Desc);
			FByteBuffer Source(bVolume ? 8 : 4, std::byte{7});
			auto Packed = bVolume
				? FRHITextureUploadData::Pack3D(Desc, 0, {0, 0, 0, 0, 0, 0, 2, 2, 2}, 2, 4, Source)
				: FRHITextureUploadData::Pack2D(Desc, 0, 0, {0, 0, 0, 0, 2, 2}, 2, Source);
			ASSERT_TRUE(Packed.has_value());
			auto Data = std::move(*Packed);
			EXPECT_EQ(Data->GetLayout().SourceOffset, 0u);
			EXPECT_EQ(Data->GetLayout().RequiredSourceBytes, Data->GetData().size());
			const auto Address = reinterpret_cast<uintptr_t>(Data->GetData().data());
			if (bVolume) Executor.GetImmediateCommandList().UpdateTexture3D(Texture, std::move(Data));
			else Executor.GetImmediateCommandList().UpdateTexture2D(Texture, std::move(Data));
			std::fill(Source.begin(), Source.end(), std::byte{0});
			Executor.Submit({}, ERHISubmitFlags::None);
			EXPECT_EQ(Context.ObservedTextureDataAddress, Address);
			EXPECT_EQ(Context.ObservedTextureData, FByteBuffer(Source.size(), std::byte{7}));
		}
	}

	TEST(FRHICommandListTests, TextureUploadLayoutsRejectIncompleteAndOverflowingSources)
	{
		const auto Incomplete = ComputeTextureUploadLayout(EPixelFormat::R8_UNORM,
			{0, 0, 0, 0, 0, 0, 2, 2, 1}, 2, 0, 3);
		ASSERT_FALSE(Incomplete.has_value());
		EXPECT_EQ(Incomplete.error(), ERHITextureUploadDataError::SourceTooSmall);
		const auto Offset = ComputeTextureUploadLayout(EPixelFormat::R8_UNORM,
			{0, 0, 0, 0, INT32_MAX, INT32_MAX, 1, 1, 1}, UINT32_MAX, UINT32_MAX, 16);
		EXPECT_FALSE(Offset.has_value());
		const auto Footprint = ComputeTextureUploadLayout(EPixelFormat::RGBA32_FLOAT,
			{0, 0, 0, 0, 0, 0, UINT32_MAX, UINT32_MAX, 1}, UINT32_MAX, 0, SIZE_MAX);
		ASSERT_FALSE(Footprint.has_value());
		EXPECT_EQ(Footprint.error(), ERHITextureUploadDataError::FootprintOverflow);
	}

	TEST(FRHICommandListTests, BufferLocksTransferOwnedBytesAtUnlock)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(8);
		auto* Locked = static_cast<std::byte*>(Immediate.LockBuffer(
			Buffer.GetReference(), 2, 3, EResourceLockMode::WriteOnly));
		Locked[0] = std::byte{4};
		Locked[1] = std::byte{5};
		Locked[2] = std::byte{6};
		const auto LockedAddress = reinterpret_cast<uintptr_t>(Locked);

		EXPECT_DEATH(Executor.Submit({}, ERHISubmitFlags::None), "");
		Immediate.UnlockBuffer(Buffer.GetReference());
		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedBufferOffset, 2u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({4, 5, 6}));
		EXPECT_EQ(Context.ObservedBufferDataAddress, LockedAddress);
		EXPECT_NE(std::find(Context.Operations.begin(), Context.Operations.end(), "WriteBuffer"),
			Context.Operations.end());
	}

	TEST(FRHICommandListTests, DiscardLocksUseExactMappedRangeAndHoldItThroughReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		const auto Before = GetBufferUploadStats();
		auto* Data = static_cast<std::byte*>(Commands.LockBuffer(Buffer, 2, 3, EResourceLockMode::WriteOnlyDiscard));
		EXPECT_EQ(Data, Buffer->Memory->data() + 2);
		Data[0] = std::byte{4}; Data[1] = std::byte{5}; Data[2] = std::byte{6};
		EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		Commands.UnlockBuffer(Buffer);
		EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		EXPECT_TRUE(Context.ObservedBufferData.empty());
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before.LiveBytes);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, reinterpret_cast<uintptr_t>(Data));
		EXPECT_EQ(Context.ObservedBufferOffset, 2u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({4, 5, 6}));
		EXPECT_EQ(Buffer->FallbackDiscardCount, 0u);
		EXPECT_TRUE(Buffer->Pool.TryAcquire(8, 1));
	}

	TEST(FRHICommandListTests, DiscardLockExhaustionFallsBackWithoutCopyingAtUnlock)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		auto Busy = Buffer->Pool.TryAcquire(8, 1);
		auto* Data = static_cast<std::byte*>(Commands.LockBuffer(Buffer, 1, 2, EResourceLockMode::WriteOnlyDiscard));
		EXPECT_NE(Data, Buffer->Memory->data() + 1);
		Data[0] = std::byte{7}; Data[1] = std::byte{8};
		const auto Address = reinterpret_cast<uintptr_t>(Data);
		Commands.UnlockBuffer(Buffer);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, Address);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({7, 8}));
		EXPECT_EQ(Buffer->FallbackDiscardCount, 1u);
	}

	TEST(FRHICommandListTests, UnsupportedMappedDiscardLocksUseOrdinaryUpload)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestBuffer>(8);
		auto* Data = static_cast<std::byte*>(Commands.LockBuffer(Buffer, 3, 1, EResourceLockMode::WriteOnlyDiscard));
		*Data = std::byte{10};
		const auto Address = reinterpret_cast<uintptr_t>(Data);
		Commands.UnlockBuffer(Buffer);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, Address);
		EXPECT_EQ(Context.ObservedBufferOffset, 3u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({10}));
	}

	TEST(FRHICommandListTests, WriteOnlyPatchesDoNotAcquireOrDiscardMappedVersions)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		*static_cast<std::byte*>(Commands.LockBuffer(Buffer, 0, 1, EResourceLockMode::WriteOnly)) = std::byte{9};
		Commands.UnlockBuffer(Buffer);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Buffer->AcquireCount, 0u);
		EXPECT_EQ(Buffer->FallbackDiscardCount, 0u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({9}));
	}

	TEST(FRHICommandListTests, AbandonedMappedWriteReleasesItsRangeWithoutReplay)
	{
		FRecordingCommandContext Context;
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		{
			FRHICommandListExecutor Executor(Context);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.LockBuffer(Buffer, 0, 1, EResourceLockMode::WriteOnlyDiscard);
			Commands.UnlockBuffer(Buffer);
			EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		}
		EXPECT_TRUE(Context.ObservedBufferData.empty());
		EXPECT_TRUE(Buffer->Pool.TryAcquire(8, 1));
	}

	TEST(FRHICommandListTests, OwningUniformRangeSurvivesItsCreatingList)
	{
		FRHIUniformBufferRange Range;
		{
			FRHICommandList Producer;
			std::array<std::byte, 16> Bytes{};
			Range = Producer.CreateUniformBufferRange(Bytes.data(), Bytes.size());
		}
		ASSERT_TRUE(Range.ResourceOwner);
		ASSERT_EQ(Range.Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.GetImmediateCommandList().EnqueueLambda([Buffer = Range.ResourceOwner] {
			EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Buffer.GetReference())->GetPendingData()->GetData().size(), 16u);
		}, 0);
		Range = {};
		Executor.Submit({}, ERHISubmitFlags::DeleteResources);
	}

	TEST(FRHICommandListTests, LaterFramesPrepareWhileRHIReplayIsDelayed)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Started, Release;
		FRHICommandListExecutor Executor(Context, Thread);
		struct FReleaseOnExit { FThreadEvent& Event; ~FReleaseOnExit() { Event.Trigger(); } } ReleaseGuard{Release};
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.EnqueueLambda([&] { Started.Trigger(); EXPECT_TRUE(Release.WaitFor(5.0)); });
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_TRUE(Started.WaitFor(1.0));
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		std::vector<FRHIUniformBufferRange> Uniforms;
		for (int Frame = 0; Frame < 4; ++Frame)
		{
			Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::BeginFrame);
			std::array<std::byte, 16> Bytes;
			Bytes.fill(static_cast<std::byte>(Frame + 10));
			Uniforms.push_back(Commands.CreateUniformBufferRange(Bytes.data(), Bytes.size()));
			Commands.WriteBuffer(Buffer, 0, Bytes);
			Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::EndFrame);
		}
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);
		EXPECT_EQ(Executor.GetStats().SynchronousOperationCount, 0u);
		EXPECT_GE(GetBufferUploadStats().LiveBytes, 64u);
		Release.Trigger();
		Thread.Flush();
		EXPECT_EQ(Executor.GetFrameNumber(), 4u);
		EXPECT_EQ(Context.ObservedBufferData, FByteBuffer(16, std::byte{13}));
		Uniforms.clear();
		Executor.Submit({}, ERHISubmitFlags::DeleteResources | ERHISubmitFlags::FlushRHIThread);
	}

	TEST(FRHICommandListTests, LogicalUniformCreationDoesNotSplitRecordedWork)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.EnqueueLambda([&Context]() {
			Context.Operations.emplace_back("RecordedBeforeSync");
		});
		std::array<uint8, 16> UniformData{};

		Immediate.CreateUniformBufferRange(
			UniformData.data(), static_cast<uint32>(UniformData.size()));

		EXPECT_TRUE(Context.Operations.empty());
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"RecordedBeforeSync"}));
	}

	TEST(FRHICommandListTests, GraphicsInitializersCompareImmutableFixedStateIdentities)
	{
		FGraphicsPipelineStateInitializer First;
		FGraphicsPipelineStateInitializer Second;

		EXPECT_EQ(First.RasterizerState, Second.RasterizerState);
		EXPECT_EQ(First.MultisampleState, Second.MultisampleState);
		EXPECT_EQ(First.DepthStencilState, Second.DepthStencilState);
		EXPECT_EQ(First.BlendState, Second.BlendState);
		EXPECT_EQ(First, Second);
		EXPECT_EQ(First.RasterizerState->GetInitializer().PolygonMode, ERHIPolygonMode::Fill);
		EXPECT_EQ(First.RasterizerState->GetInitializer().CullMode, ERHICullMode::Back);
		EXPECT_EQ(First.RasterizerState->GetInitializer().FrontFace, ERHIFrontFace::Clockwise);
		EXPECT_FALSE(First.DepthStencilState->GetInitializer().bEnableTest);
		EXPECT_FALSE(First.DepthStencilState->GetInitializer().bEnableWrite);
		EXPECT_EQ(First.DepthStencilState->GetInitializer().CompareOp, ERHIDepthCompareOp::Less);
		EXPECT_FALSE(First.BlendState->GetInitializer()[0].bEnable);
		EXPECT_EQ(First.BlendState->GetInitializer()[0].ColorWriteMask,
			ERHIColorWriteMask::All);

		const FBlendStateInitializerRHI AlphaBlend{FRHIColorBlendState::StraightAlpha()};
		Second.BlendState = RHICreateBlendState(AlphaBlend);
		EXPECT_EQ(Second.BlendState, RHICreateBlendState(AlphaBlend));
		EXPECT_NE(First, Second);
		EXPECT_NE(First.BlendState->GetInitializer(), Second.BlendState->GetInitializer());
		EXPECT_TRUE(Second.BlendState->GetInitializer()[0].bEnable);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].SrcColorFactor,
			ERHIBlendFactor::SrcAlpha);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].DstColorFactor,
			ERHIBlendFactor::OneMinusSrcAlpha);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].SrcAlphaFactor,
			ERHIBlendFactor::One);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].DstAlphaFactor,
			ERHIBlendFactor::OneMinusSrcAlpha);
	}

	TEST(FRHICommandListTests, GraphicsPipelineInitializerRejectsUnsupportedState)
	{
		FGraphicsPipelineStateInitializer Initializer;
		FTestShader VertexShader(EShaderFrequency::Vertex, 1);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 2);
		FTestVertexDeclaration VertexDeclaration;
		Initializer.BoundShaders.VertexShader = &VertexShader;
		Initializer.BoundShaders.FragmentShader = &FragmentShader;
		Initializer.VertexDeclaration = &VertexDeclaration;
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		auto& Attachment = Initializer.RenderTargetLayout
			.ColorAttachments[0].RenderTarget;
		Attachment.Format = EPixelFormat::RGBA8_UNORM;
		Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
		Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
		Attachment.InitialLayout = ERHITextureLayout::Undefined;
		Attachment.InitialAccess = ERHIAccess::None;
		Attachment.FinalLayout = ERHITextureLayout::ShaderReadOnly;
		Attachment.FinalAccess = ERHIAccess::GraphicsShaderRead;
		ASSERT_TRUE(Initializer.IsValid());

		{
			auto StateDesc = Initializer.RasterizerState->GetInitializer();
			StateDesc.CullMode = ERHICullMode::Count;
			Initializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		EXPECT_FALSE(Initializer.IsValid());
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::Count;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		EXPECT_FALSE(Initializer.IsValid());
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::One;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		Initializer.PrimitiveTopology =
			FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count;
		EXPECT_FALSE(Initializer.IsValid());
	}

	TEST(FRHICommandListTests, PipelineKeysShareImmutableDescriptionsAcrossStatesAndThreads)
	{
		FTestShader VertexShader(EShaderFrequency::Vertex, 11);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 12);
		FTestVertexDeclaration Declaration;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.BoundShaders = {&VertexShader, &FragmentShader};
		Initializer.VertexDeclaration = &Declaration;
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		auto First = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(First);
		std::array<std::optional<FGraphicsPipelineStateKey>, 8> Copies;
		std::vector<std::thread> Threads;
		for (size_t Index = 0; Index < Copies.size(); ++Index)
			Threads.emplace_back([&, Index] {
				auto Key = BuildGraphicsPipelineStateKey(Initializer, nullptr);
				if (Key) Copies[Index] = std::move(*Key);
			});
		for (auto& Thread : Threads) Thread.join();
		for (const auto& Key : Copies)
		{
			ASSERT_TRUE(Key);
			EXPECT_EQ(*Key, *First);
			EXPECT_EQ(Key->PipelineLayout, First->PipelineLayout);
			EXPECT_EQ(Key->VertexElements, First->VertexElements);
			EXPECT_EQ(Key->ColorBlendStates, First->ColorBlendStates);
		}
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		auto DifferentState = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(DifferentState);
		EXPECT_NE(*DifferentState, *First);
		EXPECT_EQ(DifferentState->PipelineLayout, First->PipelineLayout);
		EXPECT_EQ(DifferentState->VertexElements, First->VertexElements);
		EXPECT_EQ(DifferentState->ColorBlendStates, First->ColorBlendStates);
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].ColorWriteMask = ERHIColorWriteMask::Red;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		auto DifferentBlend = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(DifferentBlend);
		EXPECT_NE(DifferentBlend->ColorBlendStates, First->ColorBlendStates);
		EXPECT_EQ(First->ColorBlendStates->front().ColorWriteMask, ERHIColorWriteMask::All);
	}

	TEST(FRHICommandListTests, SharedPipelineDescriptionsExpireAfterTheirLastOwner)
	{
		FTestShader ComputeShader(EShaderFrequency::Compute, 17);
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = &ComputeShader;
		FRHICapabilities Capabilities;
		Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
		std::weak_ptr<const FPipelineLayoutDesc> Observer;
		{
			auto Key = BuildComputePipelineStateKey(Initializer, &Capabilities);
			ASSERT_TRUE(Key);
			Observer = Key->PipelineLayout;
			auto Copy = *Key;
			Key = std::unexpected(ERHIComputePipelineError::MissingShader);
			EXPECT_FALSE(Observer.expired());
			EXPECT_TRUE(Copy.PipelineLayout->BindingLayouts.empty());
		}
		EXPECT_TRUE(Observer.expired());
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyCanonicalizesInactiveState)
	{
		FTestShader VertexShader(EShaderFrequency::Vertex, 11);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 12);
		FTestVertexDeclaration VertexDeclaration;
		FGraphicsPipelineStateInitializer First;
		First.BoundShaders = {&VertexShader, &FragmentShader};
		First.VertexDeclaration = &VertexDeclaration;
		First.RenderTargetLayout.NumColorRenderTargets = 1;
		auto& Attachment = First.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Attachment.Format = EPixelFormat::RGBA8_UNORM;
		Attachment.FinalLayout = ERHITextureLayout::ShaderReadOnly;
		Attachment.FinalAccess = ERHIAccess::GraphicsShaderRead;
		FGraphicsPipelineStateInitializer Second = First;
		auto& OtherAttachment = Second.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		OtherAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		OtherAttachment.InitialLayout = ERHITextureLayout::ColorAttachment;
		OtherAttachment.InitialAccess = ERHIAccess::ColorAttachmentReadWrite;
		OtherAttachment.StoreAction = ERHIRenderTargetStoreAction::DontCare;
		OtherAttachment.FinalLayout = ERHITextureLayout::ColorAttachment;
		OtherAttachment.FinalAccess = ERHIAccess::ColorAttachmentReadWrite;
		{
			auto StateDesc = Second.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = 9.0f;
			Second.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		{
			auto StateDesc = Second.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::DstColor;
			StateDesc[1] = FRHIColorBlendState::StraightAlpha();
			Second.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		Second.RenderTargetLayout.ColorAttachments[1].RenderTarget.Format =
			EPixelFormat::BGRA8_UNORM;

		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> FirstKey;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> SecondKey;
		ASSERT_TRUE((FirstKey = BuildGraphicsPipelineStateKey(First, nullptr))) << ToString(FirstKey.error());
		ASSERT_TRUE((SecondKey = BuildGraphicsPipelineStateKey(Second, nullptr))) << ToString(SecondKey.error());
		EXPECT_EQ(*FirstKey, *SecondKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*FirstKey),
			FGraphicsPipelineStateKeyHasher{}(*SecondKey));

		{
			auto Different = First;
			Different.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::BGRA8_UNORM;
			const auto FormatKey = BuildGraphicsPipelineStateKey(Different, nullptr);
			ASSERT_TRUE(FormatKey);
			EXPECT_NE(*FirstKey, *FormatKey);
			Different = First;
			Different.MultisampleState.RasterSamples = 4;
			Different.RenderTargetLayout.ColorAttachments[0].RenderTarget.NumSamples = 4;
			const auto SampleKey = BuildGraphicsPipelineStateKey(Different, nullptr);
			ASSERT_TRUE(SampleKey);
			EXPECT_NE(*FirstKey, *SampleKey);
		}
		{
			auto StateDesc = Second.BlendState->GetInitializer();
			StateDesc[0].ColorWriteMask = ERHIColorWriteMask::Red;
			Second.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		ASSERT_TRUE((SecondKey = BuildGraphicsPipelineStateKey(Second, nullptr))) << ToString(SecondKey.error());
		EXPECT_NE(*FirstKey, *SecondKey);
	}

	TEST(FRHICommandListTests, PipelineKeysSeparateTargetsWithIdenticalCodeHashes)
	{
		FTestShader VulkanVertex(EShaderFrequency::Vertex, 91);
		FTestShader VulkanFragment(EShaderFrequency::Fragment, 92);
		FTestShader MetalVertex(EShaderFrequency::Vertex, 91, MetalShaderTarget);
		FTestShader MetalFragment(EShaderFrequency::Fragment, 92, MetalShaderTarget);
		FTestVertexDeclaration VertexDeclaration;
		FGraphicsPipelineStateInitializer Graphics;
		Graphics.BoundShaders = {&VulkanVertex, &VulkanFragment};
		Graphics.VertexDeclaration = &VertexDeclaration;
		Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
			EPixelFormat::RGBA8_UNORM;
		auto VulkanKey = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_TRUE(VulkanKey);
		Graphics.BoundShaders = {&MetalVertex, &MetalFragment};
		auto MetalKey = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_TRUE(MetalKey);
		EXPECT_NE(*VulkanKey, *MetalKey);
		EXPECT_NE(FGraphicsPipelineStateKeyHasher{}(*VulkanKey),
			FGraphicsPipelineStateKeyHasher{}(*MetalKey));
		Graphics.BoundShaders = {&VulkanVertex, &MetalFragment};
		auto Mixed = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_FALSE(Mixed);
		EXPECT_EQ(Mixed.error(), ERHIGraphicsPipelineError::ShaderTargetMismatch);

		auto VulkanCompute = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 93);
		auto MetalCompute = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 93,
			MetalShaderTarget);
		FComputePipelineStateInitializer Compute;
		Compute.ComputeShader = VulkanCompute;
		auto VulkanComputeKey = BuildComputePipelineStateKey(Compute, nullptr);
		ASSERT_TRUE(VulkanComputeKey);
		Compute.ComputeShader = MetalCompute;
		auto MetalComputeKey = BuildComputePipelineStateKey(Compute, nullptr);
		ASSERT_TRUE(MetalComputeKey);
		EXPECT_NE(*VulkanComputeKey, *MetalComputeKey);
		EXPECT_NE(FComputePipelineStateKeyHasher{}(*VulkanComputeKey),
			FComputePipelineStateKeyHasher{}(*MetalComputeKey));
	}

	TEST(FRHICommandListTests, PipelineShaderMembershipIncludesArtifactEntryAndTargetIdentity)
	{
		for (const auto Frequency : {EShaderFrequency::Vertex, EShaderFrequency::Fragment})
		{
			auto Desc = FRHIShaderCreateDesc::Create("Identity", Frequency, {}, FXxHash128{50, 1});
			Desc.ShaderIdentity = {10, 20}; Desc.SetEntryPoint("mainA");
			FTestShader Shader(Desc);
			FGraphicsPipelineStateKey Key;
			Key.VertexShaderHash = Key.FragmentShaderHash = Desc.Hash;
			Key.VertexShaderIdentity = Key.FragmentShaderIdentity = Desc.ShaderIdentity;
			Key.VertexEntryPoint = Key.FragmentEntryPoint = "mainA";
			ASSERT_TRUE(MatchesPipelineShaderIdentity(Shader, Key));
			auto Changed = Key;
			Changed.VertexShaderIdentity = Changed.FragmentShaderIdentity = {30, 40};
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.VertexEntryPoint = Changed.FragmentEntryPoint = "mainB";
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.Target.SettingsDigest.HashLow ^= 1;
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.CodeFormat = EShaderCodeFormat::Msl20Source;
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		}
		auto Desc = FRHIShaderCreateDesc::Create("ComputeIdentity", EShaderFrequency::Compute, {}, FXxHash128{50, 1});
		Desc.ShaderIdentity = {10, 20}; Desc.SetEntryPoint("mainA"); Desc.ComputeThreadGroupSize = {8, 1, 1};
		FTestShader Shader(Desc);
		FComputePipelineStateKey Key;
		Key.ComputeShaderHash = Desc.Hash; Key.ShaderIdentity = Desc.ShaderIdentity;
		Key.EntryPoint = "mainA"; Key.ComputeThreadGroupSize = Desc.ComputeThreadGroupSize;
		ASSERT_TRUE(MatchesPipelineShaderIdentity(Shader, Key));
		auto Changed = Key; Changed.ShaderIdentity.HashHigh ^= 1;
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.EntryPoint = "mainB";
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.ComputeThreadGroupSize = {16, 1, 1};
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.Target.SettingsDigest.HashLow ^= 1;
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyCanonicalizesDynamicDepthBias)
	{
		FTestShader VertexShader(EShaderFrequency::Vertex, 13);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 14);
		FTestVertexDeclaration VertexDeclaration;
		FGraphicsPipelineStateInitializer Positive;
		Positive.BoundShaders = {&VertexShader, &FragmentShader};
		Positive.VertexDeclaration = &VertexDeclaration;
		Positive.RenderTargetLayout.NumColorRenderTargets = 1;
		auto& Attachment = Positive.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Attachment.Format = EPixelFormat::RGBA8_UNORM;
		Attachment.FinalLayout = ERHITextureLayout::ShaderReadOnly;
		Attachment.FinalAccess = ERHIAccess::GraphicsShaderRead;
		{
			auto StateDesc = Positive.RasterizerState->GetInitializer();
			StateDesc.bEnableDepthBias = true;
			StateDesc.DepthBiasConstantFactor = 0.0f;
			StateDesc.DepthBiasClamp = 0.0f;
			StateDesc.DepthBiasSlopeFactor = 0.0f;
			Positive.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		FGraphicsPipelineStateInitializer Negative = Positive;
		{
			auto StateDesc = Negative.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = -0.0f;
			StateDesc.DepthBiasClamp = -0.0f;
			StateDesc.DepthBiasSlopeFactor = -0.0f;
			Negative.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}

		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> PositiveKey;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> NegativeKey;
		ASSERT_TRUE((PositiveKey = BuildGraphicsPipelineStateKey(Positive, nullptr))) << ToString(PositiveKey.error());
		ASSERT_TRUE((NegativeKey = BuildGraphicsPipelineStateKey(Negative, nullptr))) << ToString(NegativeKey.error());
		EXPECT_TRUE(Positive.IsValid());
		EXPECT_TRUE(Negative.IsValid());
		EXPECT_EQ(*PositiveKey, *NegativeKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*PositiveKey),
			FGraphicsPipelineStateKeyHasher{}(*NegativeKey));

		{
			auto StateDesc = Negative.RasterizerState->GetInitializer();
			StateDesc.DepthBiasSlopeFactor = -1.0f;
			Negative.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		ASSERT_TRUE((NegativeKey = BuildGraphicsPipelineStateKey(Negative, nullptr))) << ToString(NegativeKey.error());
		EXPECT_EQ(*PositiveKey, *NegativeKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*PositiveKey),
			FGraphicsPipelineStateKeyHasher{}(*NegativeKey));
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyValidatesVertexStreamRates)
	{
		FTestShader VertexShader(EShaderFrequency::Vertex, 21);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 22);
		FVertexDeclarationElementList Elements{};
		Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 24,
			FRHIVertexElementIdentity::EInputRate::Vertex);
		Elements[1] = FVertexElement(0, 12, EVertexElementType::Float3, 1, 24,
			FRHIVertexElementIdentity::EInputRate::Instance);
		FTestVertexDeclaration VertexDeclaration(std::move(Elements));
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.BoundShaders = {&VertexShader, &FragmentShader};
		Initializer.VertexDeclaration = &VertexDeclaration;
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		auto& Attachment = Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Attachment.Format = EPixelFormat::RGBA8_UNORM;
		Attachment.FinalLayout = ERHITextureLayout::ShaderReadOnly;
		Attachment.FinalAccess = ERHIAccess::GraphicsShaderRead;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> Key;
		ASSERT_FALSE((Key = BuildGraphicsPipelineStateKey(Initializer, nullptr)));
		EXPECT_FALSE(Initializer.IsValid());
		EXPECT_EQ(Key.error(), ERHIGraphicsPipelineError::InconsistentVertexStream);
	}

	TEST(FRHICommandListTests, ReflectedBindingArraysValidateUpdateAndCompleteness)
	{
		FPipelineLayoutDesc Layout;
		Layout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 3, ERHIBindingType::Sampler, 2);
		std::array<FRHIShaderParameterResource, 2> Resources{
			FRHIShaderParameterResource{
				.Resource = reinterpret_cast<FRHIResource*>(uintptr_t{1}),
				.SetIndex = 0, .BindingIndex = 3, .ArrayElement = 0,
				.Type = ERHIBindingType::Sampler},
			FRHIShaderParameterResource{
				.Resource = reinterpret_cast<FRHIResource*>(uintptr_t{2}),
				.SetIndex = 0, .BindingIndex = 3, .ArrayElement = 1,
				.Type = ERHIBindingType::Sampler}};
		const auto ShaderParameterUpdateResult = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		EXPECT_TRUE(ShaderParameterUpdateResult) << ToString(ShaderParameterUpdateResult.error());
		const auto ShaderBindingCompletenessResult = ValidateShaderBindingCompleteness(Layout, Resources);
		EXPECT_TRUE(ShaderBindingCompletenessResult)
			<< ToString(ShaderBindingCompletenessResult.error());

		Resources[1].ArrayElement = 2;
		const auto ShaderParameterUpdateResult2 = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		ASSERT_FALSE(ShaderParameterUpdateResult2);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().Code, ERHIShaderBindingError::ArrayElementOutOfRange);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().Index, 1u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().SetIndex, 0u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().BindingIndex, 3u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().ArrayElement, 2u);
		Resources[1].ArrayElement = 0;
		const auto ShaderBindingCompletenessResult2 = ValidateShaderBindingCompleteness(Layout, Resources);
		ASSERT_FALSE(ShaderBindingCompletenessResult2);
		Resources[1].ArrayElement = 1;
		Resources[1].Type = ERHIBindingType::Texture;
		const auto ShaderParameterUpdateResult3 = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		ASSERT_FALSE(ShaderParameterUpdateResult3);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().Code, ERHIShaderBindingError::TypeMismatch);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().ExpectedBindingType, ERHIBindingType::Sampler);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().ActualBindingType, ERHIBindingType::Texture);
	}

	TEST(FRHICommandListTests, BindingCompletenessUsesOneOrderedLinearWalk)
	{
		FPipelineLayoutDesc Layout;
		Layout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 2, ERHIBindingType::Sampler, 64);
		std::vector<FRHIShaderParameterResource> Resources;
		Resources.reserve(64);
		for (uint32 ArrayElement = 0; ArrayElement < 64; ++ArrayElement)
		{
			Resources.push_back({
				.Resource = reinterpret_cast<FRHIResource*>(
					static_cast<uintptr_t>(ArrayElement + 1)),
				.SetIndex = 0, .BindingIndex = 2, .ArrayElement = ArrayElement,
				.Type = ERHIBindingType::Sampler});
		}

		uint64 Visits = 0;
		std::vector<uint32> VisitedElements;
		RHIShaderParameterValidationInternal::VisitOrderedBindingsChecked(
			Layout, Resources,
			[&](const RHIShaderParameterValidationInternal::FBindingElement& Element,
				const FRHIShaderParameterResource&) {
					VisitedElements.push_back(Element.ArrayElement);
				}, &Visits);
		EXPECT_EQ(Visits, 64u);
		EXPECT_EQ(VisitedElements.size(), 64u);
		EXPECT_EQ(VisitedElements.front(), 0u);
		EXPECT_EQ(VisitedElements.back(), 63u);

		Resources[31].Resource = nullptr;
		Visits = 0;
		const auto VisitOrderedBindingsResult2 = RHIShaderParameterValidationInternal::ValidateOrderedBindings(
			Layout, Resources, &Visits);
		ASSERT_FALSE(VisitOrderedBindingsResult2);
		EXPECT_EQ(Visits, 32u);
		EXPECT_EQ(VisitOrderedBindingsResult2.error().Code, ERHIShaderBindingError::NullResource);
		EXPECT_DEATH_IF_SUPPORTED(RHIShaderParameterValidationInternal::VisitOrderedBindingsChecked(
			Layout, Resources, [](const auto&, const auto&) {}), "Invalid shader binding snapshot");

		Resources[31].Resource = reinterpret_cast<FRHIResource*>(uintptr_t{32});
		Resources.push_back(Resources.back());
		Resources.back().ArrayElement = 64;
		Visits = 0;
		const auto VisitOrderedBindingsResult3 = RHIShaderParameterValidationInternal::ValidateOrderedBindings(
			Layout, Resources, &Visits);
		ASSERT_FALSE(VisitOrderedBindingsResult3);
		EXPECT_EQ(Visits, 65u);
		EXPECT_EQ(VisitOrderedBindingsResult3.error().Code, ERHIShaderBindingError::UnexpectedBinding);
	}

	TEST(FRHICommandListTests, IndirectArgumentABIAndValidationAreExact)
	{
		EXPECT_EQ(sizeof(FRHIDrawIndirectArguments), 16u);
		EXPECT_EQ(sizeof(FRHIDrawIndexedIndirectArguments), 20u);
		EXPECT_EQ(sizeof(FRHIDispatchIndirectArguments), 12u);
		FTestBuffer Arguments(64, EBufferUsageFlags::DrawIndirect
			| EBufferUsageFlags::UnorderedAccess);
		EXPECT_TRUE(ValidateIndirectArgumentBuffer(&Arguments, 4,
			sizeof(FRHIDrawIndexedIndirectArguments), true));
		EXPECT_EQ(ValidateIndirectArgumentBuffer(nullptr, 0, 12, true).error(),
			ERHIIndirectCommandError::NullBuffer);
		FTestBuffer WrongUsage(64, EBufferUsageFlags::VertexBuffer);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&WrongUsage, 0, 12, true).error(),
			ERHIIndirectCommandError::MissingIndirectUsage);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 2, 12, true).error(),
			ERHIIndirectCommandError::MisalignedOffset);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 48, 20, true).error(),
			ERHIIndirectCommandError::RangeOutOfBounds);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 0, 12, false).error(),
			ERHIIndirectCommandError::Unsupported);
		EXPECT_TRUE(ValidateBufferTransition({&Arguments, 0, 20,
			ERHIAccess::ComputeShaderReadWrite,
			ERHIAccess::IndirectArgumentRead}));
	}

	TEST(FRHICommandListTests, IndirectCommandsValidatePlacementCapabilityAndPipelineState)
	{
		FIndirectTestRHI SupportedRHI;
		FScopedDynamicRHI ScopedRHI(SupportedRHI);
		FTestBuffer Arguments(64, EBufferUsageFlags::DrawIndirect);

		FRHICommandList Commands;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_DEATH(Commands.DrawIndirect(&Arguments, 0), "render-pass placement");
		Commands.BeginRenderPass(FRHIRenderPassInfo{}, "IndirectValidation");
		EXPECT_DEATH(Commands.DrawIndexedIndirect(&Arguments, 0), "active pipeline state");
		EXPECT_DEATH(Commands.DrawIndirect(&Arguments, 0), "active pipeline state");
		Commands.EndRenderPass();
		Commands.SwitchPipeline(ERHIPipeline::AsyncCompute);
		EXPECT_DEATH(Commands.DrawIndirect(&Arguments, 0), "pipeline domain");
		EXPECT_DEATH(Commands.DispatchIndirect(&Arguments, 0), "active pipeline state");

		FIndirectTestRHI UnsupportedRHI(false);
		FScopedDynamicRHI UnsupportedScope(UnsupportedRHI);
		auto ComputePipeline = MakeRefCount<FRHIComputePipelineState>();
		Commands.SetComputePipelineState(*ComputePipeline);
		EXPECT_DEATH(Commands.DispatchIndirect(&Arguments, 0), "Invalid indirect arguments");
	}

	TEST(FRHICommandListTests, IndirectCommandsReplayExactBufferAndOffset)
	{
		FIndirectTestRHI RHI;
		FScopedDynamicRHI ScopedRHI(RHI);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Arguments = MakeRefCount<FTestBuffer>(64,
			EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess);
		auto GraphicsPipeline = MakeRefCount<FRHIGraphicsPipelineState>();
		auto ComputePipeline = MakeRefCount<FRHIComputePipelineState>();

		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.SetGraphicsPipelineState(*GraphicsPipeline);
		Commands.BeginRenderPass(FRHIRenderPassInfo{}, "IndirectReplay");
		Commands.DrawIndirect(Arguments, 4);
		Commands.DrawIndexedIndirect(Arguments, 24);
		Commands.EndRenderPass();
		Commands.SetComputePipelineState(*ComputePipeline);
		Commands.DispatchIndirect(Arguments, 8);
		EXPECT_GT(Arguments->GetRefCount(), 1u);

		Executor.Submit({}, ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"PipelineState", "BeginRenderPass", "DrawIndirect",
			"DrawIndexedIndirect", "EndRenderPass", "ComputePipelineState",
			"DispatchIndirect"}));
		EXPECT_EQ(Context.ObservedIndirectBuffer, Arguments.GetReference());
		EXPECT_EQ(Context.ObservedIndirectOffset, 8u);
		EXPECT_EQ(Arguments->GetRefCount(), 1u);
	}
} // namespace Durin
