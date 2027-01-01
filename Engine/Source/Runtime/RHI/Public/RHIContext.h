#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

#include "RHIShaderParameters.h"
#include "RHIResources.h"
#include "RHIBufferUploadData.h"
#include "RHICompletion.h"
#include "RHIGPUReadback.h"
#include "RHITextureReadback.h"

namespace Durin
{
	namespace RHIPrivate { class FTranslationExecutor; }
	struct FRHIRenderPassInfo;

	// Command-specific owners with lifetimes beyond native handle destruction.
	// Borrowed on the recording thread until the next retain or command end.
	struct FRHIReplayResourceView
	{
		std::span<const std::shared_ptr<const void>> Owners;
	};
	class FRHIGraphicsPipelineState;
	class FRHIComputePipelineState;
	class FRHIViewport;
	class FRHITexture;
	class FRHITextureUploadData;
	class FRHIBreadcrumbAllocator;

	// The node's address identifies the event, including when names repeat.
	// Recording ancestry is local to a list and can differ from replay nesting.
	struct FRHIBreadcrumbNode final
	{
		const std::string_view Name;
		FRHIBreadcrumbNode(const FRHIBreadcrumbNode&) = delete;

	private:
		friend class FRHIBreadcrumbAllocator;
		friend class FRHICommandStorage;
		friend class FRHICommandListBase;

		FRHIBreadcrumbNode(std::string_view InName, const FRHIBreadcrumbNode* InParent,
			FRHIBreadcrumbAllocator& InAllocator, bool bInScoped)
			: Name(InName), Parent(InParent), Allocator(InAllocator), bScoped(bInScoped) {}

		const FRHIBreadcrumbNode* const Parent;
		FRHIBreadcrumbAllocator& Allocator;
		const bool bScoped;
	};

	namespace RHIValidation
	{
#if !ENABLE_RHI_VALIDATION
		inline constexpr bool IsEnabled() { return false; }
#else
		RHI_API bool IsEnabled();
#endif
	}

	// Per-execution platform data shared by the begin, child translation and end.
	struct FRHIParallelRenderPassState
	{
		virtual ~FRHIParallelRenderPassState() = default;
#if ENABLE_RHI_VALIDATION
		FName ValidationPassName;
		FRHIRenderTargetLayout ValidationLayout;
#endif
	};
	struct IRHIPlatformRenderPassChild
	{
		virtual ~IRHIPlatformRenderPassChild() = default;
	};

	// Owns a sealed prefix of queue work, including waits, signals and native storage.
	struct IRHIPlatformCommandBatch
	{
		virtual ~IRHIPlatformCommandBatch() = default;
	};

	// Device-owned consumer. The replay owner transfers each ready prefix in executor order.
	struct IRHICommandSubmission
	{
		virtual ~IRHICommandSubmission() = default;
		using FBatches = std::span<std::unique_ptr<IRHIPlatformCommandBatch>>;
		virtual void Submit(FBatches Batches) = 0;
	};

	// Commands shared by graphics and compute execution.
	class IRHIComputeContext
	{
		friend class FRHICommandListBase;
	protected:
		ERHIPipeline ExecutingPipeline = ERHIPipeline::Graphics;
	public:
		auto GetPipeline() const -> ERHIPipeline { return ExecutingPipeline; }
		virtual ~IRHIComputeContext() = default;
		virtual auto RHISetComputePipelineState(FRHIComputePipelineState&) -> void
		{
			checkf(false, "This RHI context does not support compute pipelines.");
		}
		virtual auto RHIDispatch(uint32, uint32, uint32) -> void
		{
			checkf(false, "This RHI context does not support compute dispatch.");
		}
		virtual auto RHIDispatchIndirect(FRHIBuffer*, uint64) -> void
		{ checkf(false, "This RHI context does not support indirect dispatch."); }
		virtual auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void = 0;
		virtual auto RHIBeginBreadcrumbGPU(const FRHIBreadcrumbNode& Node) -> void = 0;
		virtual auto RHIEndBreadcrumbGPU(const FRHIBreadcrumbNode& Node) -> void = 0;
		virtual auto RHIBeginGPUTiming(FRHIGPUTimingQuery& Query) -> void
		{ requiref(false, "This RHI context does not support GPU timing."); }
		virtual auto RHIEndGPUTiming(FRHIGPUTimingQuery& Query) -> void
		{ requiref(false, "This RHI context does not support GPU timing."); }
		// GPU backends retain this opaque resource set in every touched payload,
		// including intermediate submissions. Command storage retires separately.
		// Copy borrowed spans during translation. CPU-only contexts need no lease.
		virtual auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void {}
		// The view is valid until detach. Read its spans only during a command.
		// Backends without native payload capture keep the complete replay lease.
		virtual void RHISetReplayResourceView(std::shared_ptr<void> Owner, const FRHIReplayResourceView* View)
		{
			RHISetReplayStorageOwner(std::move(Owner));
		}
		// Explicit execution batches may coalesce on one physical queue.
		virtual auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void
		{ requiref(false, "This RHI context does not support explicit GPU submissions."); }
		virtual auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void
		{ requiref(false, "This RHI context does not support explicit GPU submissions."); }
		void TransitionLocal(std::span<const FRHITransitionInfo> Infos)
		{
			RHITransition({Infos, GetPipeline()});
		}
		virtual void RHITransition(const FRHIResolvedTransitionBatch& Batch) = 0;
		RHI_API void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos);
		// Observation cannot suppress or duplicate the physical publication.
		virtual void RHIObserveTrackedAccess(std::span<const FRHITrackedAccessInfo>) {}
		virtual auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
		{ requiref(false, "This RHI context does not support transient aliasing."); }
		virtual auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void {}
		virtual auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void
		{
			if (const auto& Batch = Transition->GetResolvedBatch(); !Batch.Entries().empty()) RHITransition(Batch);
		}
		virtual auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void = 0;
		virtual auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void = 0;
		virtual auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void = 0;
		virtual auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void = 0;
		// Leaves the written range in TransferWrite for an explicit caller or graph barrier.
		virtual auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void = 0;
		virtual auto RHIInitializeTexture(FRHITexture* Texture) -> void = 0;
		// Uploads leave the affected mip/slice in TransferWrite; callers transition to its next use.
		// Upload is borrowed for this call. Copy into backend-owned staging before returning.
		virtual auto RHIUpdateTexture(FRHITexture& Texture, const FRHITextureUploadData& Upload) -> void = 0;
		virtual auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool = 0;
		// Never wait for GPU completion. Unsupported backends publish failure.
		virtual auto RHIEnqueueTextureReadback(FRHITexture* Texture, uint32 MipIndex,
			uint32 ArraySlice, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void { Request->Fail(); }
		virtual auto RHIPollReadbacks() -> void {}
		virtual auto RHIEnqueueBufferReadback(FRHIBuffer*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void { Request->Fail(); }
		virtual auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState&) -> void {}
		virtual auto RHIBlockUntilGPUIdle() -> void = 0;
	};

	class IRHICommandContext : public IRHIComputeContext
	{
#if ENABLE_RHI_VALIDATION
		friend class FValidationContext;
		IRHICommandContext* WrappedContext = nullptr;
		IRHICommandContext* WrappingContext = nullptr;
#endif
	protected:
		bool HasValidationContext() const
		{
			return &GetHighestLevelContext() != this;
		}

	public:
		// Native writes and command-list lifetime events have no matching decorated call.
#if ENABLE_RHI_VALIDATION
		RHI_API void ValidateAccess(const FRHIResourceRange& Range, ERHIAccess Access,
			RHIValidation::EAccessCheck Mode = RHIValidation::EAccessCheck::Exact);
		RHI_API void FlushValidation();
		RHI_API void FlushValidationForSubmit();
		RHI_API void RecordValidationAccess(const FRHIResourceRange& Range, ERHIAccess Access);
#else
		void ValidateAccess(const FRHIResourceRange&, ERHIAccess, RHIValidation::EAccessCheck = RHIValidation::EAccessCheck::Exact) {}
		void FlushValidation() {}
		void FlushValidationForSubmit() {}
		void RecordValidationAccess(const FRHIResourceRange&, ERHIAccess) {}
#endif
		// Native helpers may submit another public operation through the existing chain.
		auto GetHighestLevelContext() -> IRHICommandContext&
		{
			return const_cast<IRHICommandContext&>(std::as_const(*this).GetHighestLevelContext());
		}

		auto GetHighestLevelContext() const -> const IRHICommandContext&
		{
#if ENABLE_RHI_VALIDATION
			if (WrappingContext) return *WrappingContext;
#endif
			return *this;
		}

		// Native consumers only. Command execution stays on the outer context.
		auto GetLowestLevelContext() -> IRHICommandContext&
		{
#if ENABLE_RHI_VALIDATION
			if (WrappedContext) return *WrappedContext;
#endif
			return *this;
		}

		// Resolve a physical queue for an explicit submission. Single-context
		// backends validate the requested queue in RHIBeginGPUSubmission.
		virtual auto RHIGetQueueContext(FRHIQueueId Queue) -> IRHICommandContext* { return this; }
		virtual auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void = 0;
		// Direct replay may hand off the entire pending prefix, never extract it.
		auto RHISubmitCommands() -> void { RHISubmitCommands(RHIFinalizePendingCommands()); }

	private:
		friend class FRHICommandListBase;
		friend class FRHICommandListExecutor;
		friend class RHIPrivate::FTranslationExecutor;

		// Seal only this encoder, preserving the logical submission and other queue tails.
		virtual auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		// Seal the complete pending prefix on the replay owner. A null batch represents no work.
		virtual auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> = 0;
		virtual auto RHIGetCommandSubmission() -> IRHICommandSubmission& = 0;
		auto RHISubmitCommands(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void
		{
			if (Batch) RHIGetCommandSubmission().Submit({&Batch, 1});
		}
		// Return the native prefix that must be submitted before the corresponding backend operation.
		// An empty result requires no submission at that boundary.
		virtual auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		// EndFrame is a submission boundary. Backends may attach their frame retirement signal here.
		virtual auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> { return RHIFinalizePendingCommands(); }
	public:
		virtual auto RHIEndFrame() -> void = 0;
		virtual auto RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, FName InName) -> void = 0;
		virtual auto RHIEndRenderPass() -> void = 0;
		virtual auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void = 0;
		virtual auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void = 0;
		virtual auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void = 0;
		virtual auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void = 0;
		virtual auto RHISetDepthBias(float InConstantFactor, float InClamp,
			float InSlopeFactor) -> void = 0;
		virtual auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void = 0;
		virtual auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void = 0;
		virtual auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void = 0;
		virtual auto RHIDraw(const FRHIDrawArguments& Arguments) -> void = 0;
		virtual auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void = 0;
		virtual auto RHIDrawIndirect(FRHIBuffer*, uint64) -> void
		{ checkf(false, "This RHI context does not support indirect draw."); }
		virtual auto RHIDrawIndexedIndirect(FRHIBuffer*, uint64) -> void
		{ checkf(false, "This RHI context does not support indexed indirect draw."); }
		// Backends advertising RHISupportsParallelRenderPasses must return the native state for dispatched children.
		virtual auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo&, FName)
			-> std::unique_ptr<FRHIParallelRenderPassState> { return {}; }
		virtual auto RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
			std::span<std::unique_ptr<IRHIPlatformRenderPassChild>>) -> void { require(false); }

	};
}
