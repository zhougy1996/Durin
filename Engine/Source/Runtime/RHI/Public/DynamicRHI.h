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
	struct FRHIMemoryHeapStatistics
	{
		uint64 UsageBytes = 0;
		uint64 BudgetBytes = 0;
	};

	// Snapshots backend memory usage without waiting.
	struct FRHIMemoryStatistics
	{
		static constexpr uint32 MaxHeapCount = 16;

		std::array<FRHIMemoryHeapStatistics, MaxHeapCount> Heaps = {};
		uint32 HeapCount = 0;
	};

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
		RHI_API virtual auto RHIGetMemoryStatistics() const -> FRHIMemoryStatistics;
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
		virtual auto RHICreateShader(const FShaderCode& CreateDesc) noexcept -> TRefCountPtr<FRHIShader> = 0;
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
