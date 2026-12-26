#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHICompletion.h"
#include "RHITransition.h"
#include "RHIFwd.h"
#include "RHIContext.h"
#include "RHIDefinitions.h"
#include "RHIInitialization.h"
#include "RHIPresentation.h"
#include "PixelFormat.h"
#include "RHIResources.h"
#include "RHICapabilities.h"
#include "RHIPipelineCreation.h"

namespace Durin
{
	enum class ERHICommandListExecutorMode : uint8
	{
		Inline,
		Threaded,
	};

	struct FRHICommandListExecutorStats
	{
		ERHICommandListExecutorMode Mode = ERHICommandListExecutorMode::Inline;
		uint64 RecordedCommandCount = 0;
		uint64 RecordedPayloadBytes = 0;
		uint64 SubmittedBatchCount = 0;
		uint64 SubmissionGroupCount = 0;
		uint64 ReplayDurationNanoseconds = 0;
		uint64 WaitCount = 0;
		uint64 SynchronousOperationCount = 0;
		uint64 PendingBatchCount = 0;
		uint64 PendingPayloadBytes = 0;
		uint64 LastSubmittedSerial = 0;
		uint64 CompletedSerial = 0;
		uint64 WaitDurationNanoseconds = 0;
		uint64 PeakQueueEntryCount = 0;
		uint64 PeakQueueBatchCount = 0;
		uint64 PeakQueuePayloadBytes = 0;
	};
	// Reports occupancy and counters. Zero capacity means no fixed entry limit.
	struct FRHICacheStatistics
	{
		uint64 Capacity = 0;
		uint64 Occupancy = 0;
		uint64 Hits = 0;
		uint64 Misses = 0;
		uint64 NativeCreations = 0;
		uint64 Evictions = 0;
		uint64 FailedCandidates = 0;
	};

	// Snapshots graphics cache, descriptor-pool, and persistence behavior without a GPU wait.
	struct FRHIPipelineCacheStatistics
	{
		FRHICacheStatistics DescriptorSnapshots;
		FRHICacheStatistics StructuralLayouts;
		FRHICacheStatistics GraphicsPipelines;
		FRHICacheStatistics ComputePipelines;
		uint64 DescriptorValueCapacity = 0;
		uint64 DescriptorValueOccupancy = 0;
		uint64 DescriptorAllocations = 0;
		uint64 DescriptorPoolExpansions = 0;
		uint64 PersistentLoads = 0;
		uint64 PersistentSaves = 0;
		uint64 PersistentRejects = 0;
		uint64 PersistentBytes = 0;
	};

	enum class ERHIMemoryAllocationClass : uint8
	{
		DeviceLocal,
		DynamicUpload,
		TransferUpload,
		TransferReadback,
		Count
	};

	// Reports live pressure and resettable lifetime counters for one memory intent.
	struct FRHIMemoryClassStatistics
	{
		uint64 LiveAllocationCount = 0;
		uint64 LiveBytes = 0;
		uint64 PeakLiveBytes = 0;
		uint64 AllocationCount = 0;
		uint64 AllocationBytes = 0;
		uint64 AllocationFailureCount = 0;
		uint64 DedicatedAllocationCount = 0;
		uint64 PeakAllocationBytes = 0;
		uint64 ArenaCapacityBytes = 0;
		uint64 ArenaLiveBytes = 0;
		uint64 ArenaHighWaterBytes = 0;
		uint64 ArenaReuseCount = 0;
		uint64 ArenaOverflowCount = 0;
		uint64 ArenaOversizeCount = 0;
		uint64 ArenaWaitCount = 0;
	};

	struct FRHIMemoryHeapStatistics
	{
		uint64 UsageBytes = 0;
		uint64 BudgetBytes = 0;
	};

	// Snapshots backend memory, transfer, wait, and retirement pressure without waiting.
	struct FRHIMemoryStatistics
	{
		static constexpr uint32 AllocationClassCount =
			static_cast<uint32>(ERHIMemoryAllocationClass::Count);
		static constexpr uint32 MaxHeapCount = 16;

		std::array<FRHIMemoryClassStatistics, AllocationClassCount> Classes = {};
		std::array<FRHIMemoryHeapStatistics, MaxHeapCount> Heaps = {};
		uint32 HeapCount = 0;
		uint64 UploadOperationCount = 0;
		uint64 UploadBytes = 0;
		uint64 PeakUploadBytesPerFrame = 0;
		uint64 ReadbackOperationCount = 0;
		uint64 ReadbackBytes = 0;
		uint64 PeakReadbackBytesPerFrame = 0;
		uint64 GPUWaitCount = 0;
		uint64 GPUWaitNanoseconds = 0;
		uint64 RetirementPendingCount = 0;
		uint64 RetirementHighWater = 0;
		uint64 RetirementReleasedCount = 0;
		uint64 RetirementMaxTokenLag = 0;
	};

	struct FRHIDiagnosticAvailability
	{
		bool bRequested = false;
		bool bDebugUtilsSupported = false;
		bool bDebugUtilsActive = false;
		bool bValidationLayerSupported = false;
		bool bValidationLayerActive = false;
		bool bMessengerActive = false;
	};

	struct FRHIDiagnosticMessageStatistics
	{
		uint64 Total = 0, Error = 0, Warning = 0, Information = 0, Verbose = 0;
		uint64 General = 0, Validation = 0, Performance = 0;
		uint64 Truncation = 0, RecursionDrop = 0;
	};

	struct FRHIDiagnosticNamingStatistics
	{
		uint64 NamingAttempts = 0, NamingFailures = 0, NamingUnavailableSkips = 0;
		uint64 LabelBegins = 0, LabelEnds = 0, LabelUnavailableSkips = 0;
		uint64 InvalidRegionCount = 0, ActiveRegionDepth = 0, RegionHighWater = 0;
	};

	struct FRHICompletionDiagnosticStatistics
	{
		uint64 LastSubmittedToken = 0;
		uint64 CompletedToken = 0;
		uint64 PendingSubmissions = 0;
		// Native command buffers, including untokened transfers and presentation.
		uint64 CompletedCommandBuffers = 0, FailedCommandBuffers = 0;
		uint64 CompletionLatencyNanoseconds = 0, MaxCompletionLatencyNanoseconds = 0;
	};

	struct FRHIGPUTimingStatistics
	{
		uint64 IntervalCapacity = 0, AllocatedPages = 0, LiveIntervals = 0;
		uint64 PendingIntervals = 0, ReadyIntervals = 0, IntervalHighWater = 0;
		uint64 ExhaustionCount = 0, AllocationFailureCount = 0;
		uint64 ReuseCount = 0, InvalidRecordingCount = 0;
		uint64 ResultPollCount = 0, ReadyResultCount = 0;
		uint64 ConversionOverflowCount = 0, InvalidResultCount = 0;
	};

	struct FRHIDiagnosticSnapshot
	{
		FRHIDiagnosticAvailability Availability;
		FRHICommandListExecutorStats Executor;
		FRHIPipelineCacheStatistics PipelineCache;
		FRHIMemoryStatistics Memory;
		FRHICompletionDiagnosticStatistics Completion;
		FRHIDiagnosticMessageStatistics Messages;
		FRHIDiagnosticNamingStatistics Naming;
		FRHIGPUTimingStatistics Timing;
	};

	RHI_API auto FormatRHIDiagnosticSnapshot(
		const FRHIDiagnosticSnapshot& Snapshot) -> std::string;

	// Describes one window-backed viewport.
	struct FRHIViewportCreateInfo
	{
		FRHIPresentationTarget PresentationTarget;
		uint32 SizeX = 0;
		uint32 SizeY = 0;
		bool bIsFullscreen = false;
		EPixelFormat PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM;
		EViewportPresentationPolicy PresentationPolicy =
			EViewportPresentationPolicy::FramePaced;
	};

	// Defines the backend-neutral device interface used to create resources and submit frame work.
	class FDynamicRHI
	{
	public:
		RHI_API FDynamicRHI();

		RHI_API virtual ~FDynamicRHI();

		// Native integrations only. Portable work stays on the decorated device.
		virtual auto GetNativeRHI() -> FDynamicRHI& { return *this; }

		// Initializes the backend without a concrete window on the RHI execution thread.
		// On failure the backend releases partial state before propagating the exception.
		// The RHI owner destroys failed backends without calling runtime Shutdown.
		virtual auto Init(ERHIInitializationMode Mode) -> void = 0;
		virtual auto Shutdown() -> void = 0;
		RHI_API virtual auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities&;
		// Creates owning metadata without a native submission or an RHI-thread wait.
		// Unsupported topology or invalid descriptions return null.
		// Cross-queue resource handoffs and execution edges are independent of
		// native event support. A local split can use a full barrier at End.
		RHI_API virtual auto RHICreateTransition(FRHITransitionDesc Desc)
			-> std::shared_ptr<FRHITransition>;
		// Observes published metadata without dispatching CPU work or waiting for GPU.
		RHI_API virtual auto RHIGetCompletionStatus(const FRHIGPUSyncPointRef& SyncPoint) const
			-> ERHIGPUSubmissionState;
		// GPU timeout excludes the CPU dispatch needed to reach the backend owner.
		// Intended for readback, bounded pool pressure, pacing and shutdown only.
		RHI_API virtual auto RHIWaitForCompletion(const FRHIGPUSyncPointRef& SyncPoint,
			uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult;
		RHI_API virtual auto RHIGetCapabilities() const -> const FRHICapabilities*;
		// Native backends publish initialized constants before returning to the recording thread.
		RHI_API virtual auto RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage, FByteView InitialData,
			std::span<FRHIResource* const> References) -> TRefCountPtr<FRHIUniformBuffer>;
		// Counters accumulate for the device lifetime until explicitly reset.
		RHI_API virtual auto RHIGetPipelineCacheStatistics() const
			-> FRHIPipelineCacheStatistics;
		// Clears accumulated counters while preserving capacities and live occupancy.
		RHI_API virtual auto RHIResetPipelineCacheStatistics() -> void;
		RHI_API virtual auto RHIGetMemoryStatistics() const -> FRHIMemoryStatistics;
		RHI_API virtual auto RHIResetMemoryStatistics() -> void;
		// Owner-thread snapshot; bounded and never waits for GPU completion.
		RHI_API virtual auto RHIGetDiagnosticSnapshot() const
			-> FRHIDiagnosticSnapshot;
		// Owner-thread reset preserving capabilities, capacities, and live state.
		RHI_API virtual auto RHIResetDiagnosticStatistics() -> void;
		// Timestamp support is a precondition; supported creation grows storage as needed.
		RHI_API virtual auto RHICreateGPUTimingQuery() noexcept -> TRefCountPtr<FRHIGPUTimingQuery>;
		RHI_API virtual auto RHIGetGPUTimingResult(
			const FRHIGPUTimingQuery* Query) const -> FRHIGPUTimingResult;

		virtual auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void = 0;
		virtual auto RHIEndFrame() -> void = 0;

		// Prepare the platform target on the main thread. Inline creation runs on
		// the rendering execution thread; coordination layers dispatch as needed.
		virtual auto RHICreateViewport(const FRHIViewportCreateInfo& CreateInfo)
			-> TRefCountPtr<FRHIViewport> = 0;
		// Inline back-buffer mutation runs on the rendering execution thread,
		// ordered after earlier draws. Threaded backends retain main-thread entry.
		virtual auto RHIResizeViewport(FRHIViewport* InViewport, uint32 InSizeX, uint32 InSizeY, bool bIsFullscreen) -> void = 0;

		// Pipeline compilation may return null; this is distinct from device/allocation failure.
		virtual auto RHICreateGraphicsPipelineState(FName DebugName, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> = 0;
		// Pipeline compilation may return null; OOM, device faults and unexpected exceptions are terminal.
		RHI_API virtual auto RHICreateComputePipelineState(FName DebugName, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState>;
		virtual auto RHIGetDefaultContext() -> IRHICommandContext* = 0;

		// The translation chain owns both objects. Destroy the decorator first on cancellation.
		struct FRecordingContext
		{
			FRecordingContext() = default;
			explicit FRecordingContext(std::unique_ptr<IRHICommandContext> Context) : Native(std::move(Context)) {}
			FRecordingContext(FRecordingContext&&) noexcept = default;
			auto operator=(FRecordingContext&& Other) noexcept -> FRecordingContext&
			{
				// Unlink before replacing the native owner, including cancellation.
#if ENABLE_RHI_VALIDATION
				Validation = std::move(Other.Validation);
#endif
				Native = std::move(Other.Native);
				return *this;
			}

			std::unique_ptr<IRHICommandContext> Native;
#if ENABLE_RHI_VALIDATION
			std::unique_ptr<IRHICommandContext> Validation;
#endif
			auto Get() const -> IRHICommandContext*
			{
#if ENABLE_RHI_VALIDATION
				if (Validation) return Validation.get();
#endif
				return Native.get();
			}
		};

	private:
		friend class FRHICommandListBase;
		friend class FRHICommandListExecutor;
		friend class RHIPrivate::FTranslationExecutor;
		friend class FValidationRHI;
		friend struct FRHISubmissionTestAccess;

		// Only the executor can create independent recordings or close a deletion boundary.
		virtual auto RHIGetCommandContext(ERHIPipeline) noexcept -> FRecordingContext { return {}; }

	public:
		struct FRHIFinalizeContextsArgs
		{
			FRecordingContext Graphics;
			FRecordingContext AsyncCompute;
			bool bRenderPassChild = false;

			auto Get(ERHIPipeline Pipeline) -> FRecordingContext&
			{
				require(IsSingleRHIPipeline(Pipeline));
				return Pipeline == ERHIPipeline::AsyncCompute ? AsyncCompute : Graphics;
			}
		};
		struct FRHIFinalizeContextsResult
		{
			std::unique_ptr<IRHIPlatformCommandBatch> Graphics;
			std::unique_ptr<IRHIPlatformCommandBatch> AsyncCompute;
			std::unique_ptr<IRHIPlatformRenderPassChild> RenderPassChild;
		};
	private:
		// Consume every active context once on the translating thread. Results outlive the encoders.
		virtual auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&&) noexcept -> FRHIFinalizeContextsResult
		{
			require(false);
			return {};
		}

	public:
		virtual auto RHISupportsParallelTranslate() const -> bool { return false; }
		virtual auto RHISupportsParallelRenderPasses() const -> bool { return false; }
		// Recording-thread query. Only inspect immutable resource identity here.
		virtual auto RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource>) const -> bool { return true; }
	private:
		// The job acquires its child context on first replay and finalizes it once.
		// The parent keeps the parallel pass alive until all children have joined.
		virtual auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState&) noexcept
			-> FRecordingContext { return {}; }
	public:
		virtual auto RHIGetViewportBackBuffer(FRHIViewport* InViewportRHI) -> TRefCountPtr<FRHITexture> = 0;

		virtual auto RHICreateVertexDeclaration(const FVertexDeclarationElementList& Elements) noexcept -> TRefCountPtr<FRHIVertexDeclaration> = 0;
		// Optional typed paths must qualify the exact range and access before creating a view.
		virtual auto RHIIsTypedBufferViewSupported(const FRHIBuffer*, const FRHIViewDesc&) const -> bool { return false; }

		// Checks the exact format and usage contract without allocating a resource.
		virtual auto RHIIsTextureSupported(const FRHITextureCreateDesc& CreateDesc) const -> bool = 0;
		// Required-success native creation. Check capability support before calling.
		virtual auto RHICreateTexture(FRHICommandListBase& RHICmdList, const FRHITextureCreateDesc& CreateDesc) noexcept -> FTextureRHIRef = 0;
		virtual auto RHISupportsTransientAliasing() const -> bool { return false; }
		// Optional root admission precedes every handoff. Refusal leaves the entire
		// identical-descriptor chain on ordinary storage. Accepted aliases cannot fail over.
		RHI_API virtual auto RHITryCreateTransientTextureRoot(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef;
		RHI_API virtual auto RHITryCreateTransientBufferRoot(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef;
		// Source must be aliasable and descriptor-compatible. Native failure is terminal.
		// The returned resource owns the shared backing independently of graph lifetime.
		RHI_API virtual auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef;
		RHI_API virtual auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef;
	private:
		// Called on the RHI owner after cascading wrapper destruction.
		// Seal native deletes without flushing recordings or waiting for the GPU.
		virtual void RHIProcessDeleteQueue() {}

	public:
		// Process CPU retirement and completed GPU deletions without waiting for GPU idle.
		// Called on the rendering thread before allocating under memory pressure.
		RHI_API virtual auto RHICollectCompletedResources() -> void;
		// Updates a stable texture identity. Backends may override this to update
		// descriptor or bindless state together with the referenced allocation.
		RHI_API virtual auto RHIUpdateTextureReference(
			FRHITextureReference* TextureReference,
			FRHITexture* NewTexture) -> void;
		RHI_API virtual auto RHICreateBlendState(const FBlendStateInitializerRHI& Initializer) -> FBlendStateRHIRef;
		RHI_API virtual auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer) -> FRasterizerStateRHIRef;
		RHI_API virtual auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer) -> FDepthStencilStateRHIRef;
		virtual auto RHICreateSampler(const FRHISamplerDesc& CreateDesc) noexcept -> TRefCountPtr<FRHISampler> = 0;
		virtual auto RHICreateShader(const FRHIShaderCreateDesc& CreateDesc) noexcept -> TRefCountPtr<FRHIShader> = 0;
		virtual auto RHICreateBuffer(FRHICommandListImmediate& RHICmdList, const FRHIBufferCreateDesc& CreateDesc) noexcept -> FBufferRHIRef = 0;
		RHI_API virtual auto RHICreateShaderResourceView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FShaderResourceViewRHIRef;
		RHI_API virtual auto RHICreateUnorderedAccessView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef;
		// Required-success immutable view creation; validate external descriptions before calling.
		RHI_API virtual auto RHICreateUniformBufferView(
			FRHIBuffer* Buffer,
			const FRHIBufferViewDesc& Desc
		) noexcept -> TRefCountPtr<FRHIUniformBufferView>;
		RHI_API auto RHILockBuffer(FRHICommandListImmediate& RHICmdList, FRHIBuffer* Buffer, uint32 Offset, uint32 Size, EResourceLockMode LockMode) -> void*;
		RHI_API auto RHIUnlockBuffer(FRHICommandListImmediate& RHICmdList, FRHIBuffer* Buffer) -> void;
		// Synchronizes submitted work and returns one tightly packed subresource.
		RHI_API virtual auto RHIReadTexture2D(
			FRHICommandListImmediate& RHICmdList,
			FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			FByteBuffer& OutData
		) -> bool;

		RHI_API auto RHIBlockUntilGPUIdle() -> void;

		RHI_API virtual auto RHIGetPipelineStateCache() -> FRHIPipelineStateCache*;
		RHI_API virtual auto RHIGetPipelineCreationStatistics() const -> FRHIPipelineCreationStatistics;
	protected:
		RHI_API auto InitializePipelineStateCache(const FRHICapabilities& DeviceCapabilities, FRHIPipelineCompileBackend Backend) -> void;
		RHI_API auto PublishCapabilities(FRHICapabilities InCapabilities) -> void;
		RHI_API auto ClearCapabilities() -> void;

	private:
		friend RHI_API auto RHIExit() -> void;
		std::unique_ptr<FRHIPipelineStateCache> PipelineStateCache;
		std::optional<FRHICapabilities> Capabilities;
	};

	extern RHI_API FDynamicRHI* GDynamicRHI;

	// Creates the platform RHI implementation selected during runtime startup.
	class IDynamicRHIModule : public IModuleInterface
	{
	public:
		RHI_API virtual auto CreateRHI() -> FDynamicRHI* = 0;
	};

	template<typename TRHI>
	FORCEINLINE auto CastDynamicRHI(FDynamicRHI* InDynamicRHI) -> TRHI*
	{
		return InDynamicRHI ? dynamic_cast<TRHI*>(&InDynamicRHI->GetNativeRHI()) : nullptr;
	}

	template<typename TRHI>
	FORCEINLINE auto GetDynamicRHI() -> TRHI*
	{
		return CastDynamicRHI<TRHI>(GDynamicRHI);
	}
}
