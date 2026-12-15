#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

#include "RHIShaderParameters.h"
#include "RHIResources.h"
#include "RHICompletion.h"
#include "RHIGPUReadback.h"
#include "RHITextureReadback.h"
#include "Experimental/RHITransition.h"

namespace Durin
{
	struct FRHIRenderPassInfo;
	class FRHIGraphicsPipelineState;
	class FRHIComputePipelineState;
	class FRHIViewport;
	class FRHITexture;
	class FRHIGPUTimingQuery;
	class FRHIQueueTransfer;

	// Per-execution platform data shared by the begin, child translation and end.
	struct FRHIParallelRenderPassState { virtual ~FRHIParallelRenderPassState() = default; };
	struct IRHIPlatformRenderPassChild { virtual ~IRHIPlatformRenderPassChild() = default; };

	// Owns a sealed prefix of queue work, including waits, signals and native storage.
	struct IRHIPlatformCommandBatch
	{
		virtual ~IRHIPlatformCommandBatch() = default;
	};

	// Commands shared by graphics and compute execution.
	class IRHIComputeContext
	{
	public:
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
		virtual auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void = 0;
		virtual auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void = 0;
		virtual auto RHIBeginDiagnosticRegion(std::string_view Name) -> void = 0;
		virtual auto RHIEndDiagnosticRegion() -> void = 0;
		virtual auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery*) -> void {}
		virtual auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery*) -> void {}
		// GPU backends retain this opaque resource set in every touched payload,
		// including intermediate submissions. Command storage retires separately.
		// Copy borrowed spans during translation. CPU-only contexts need no lease.
		virtual auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void {}
		// Explicit execution batches may coalesce on one physical queue. Waits are
		// GPU ordering requirements, never CPU waits inserted between callbacks.
		virtual auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void
		{ requiref(false, "This RHI context does not support explicit GPU submissions."); }
		virtual auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void
		{ requiref(false, "This RHI context does not support explicit GPU submissions."); }
		virtual auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void
		{ requiref(false, "This RHI context does not support queue ownership transfers."); }
		virtual auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void
		{ requiref(false, "This RHI context does not support queue ownership transfers."); }
		virtual auto RHITransitionBuffers(std::span<const FRHIBufferTransition> Transitions) -> void = 0;
		virtual auto RHITransitionTextures(std::span<const FRHITextureTransition> Transitions) -> void = 0;
		virtual auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
		{ requiref(false, "This RHI context does not support transient aliasing."); }
		virtual auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void {}
		virtual auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void
		{
			if (!Transition->GetBufferTransitions().empty())
				RHITransitionBuffers(Transition->GetBufferTransitions());
			if (!Transition->GetTextureTransitions().empty())
				RHITransitionTextures(Transition->GetTextureTransitions());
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
		virtual auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void = 0;
		virtual auto RHIInitializeTexture(FRHITexture* Texture) -> void = 0;
		// Uploads leave the affected mip/slice in TransferWrite; callers transition to its next use.
		virtual auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void = 0;
		virtual auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
			const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch,
			uint32 SourceDepthPitch, FByteView SourceData) -> void = 0;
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
	public:
		// Acquire on the replay owner. A backend with a single encoder may return null to
		// continue serial translation on this context. Finalize seals only this chain.
		// The owner enqueues nonempty results in input order without submitting to the GPU.
		virtual auto RHIAcquirePrimaryContext() -> std::unique_ptr<IRHICommandContext> { return {}; }
		// Called on the owner before any worker starts. Null Pass denotes buffer copies.
		// Isolated contexts must never borrow mutable parent state or submit work.
		virtual auto RHICanTranslatePrimary(const FRHIRenderPassInfo* Pass) const -> bool { return false; }
		// Acquire once per compatible job. Passes contains only the graphics passes
		// in replay order. Consume the span here, before worker replay begins.
		virtual auto RHIAcquireIndependentPrimary(std::span<const FRHIRenderPassInfo* const> Passes) -> std::unique_ptr<IRHICommandContext>
		{
			require(false);
			return {};
		}
		virtual auto RHIFinalizePrimaryTranslation() -> std::unique_ptr<IRHIPlatformCommandBatch> { require(false); return {}; }
		virtual auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch>) -> void { require(false); }
		// Resolve a physical queue for an explicit submission. Single-context
		// backends validate the requested queue in RHIBeginGPUSubmission.
		virtual auto RHIGetQueueContext(FRHIQueueId Queue) -> IRHICommandContext* { return this; }
		virtual auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void = 0;
		// Finalization and submission run on the replay owner. A null batch represents an empty prefix.
		virtual auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> = 0;
		virtual auto RHISubmitCommandLists(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void = 0;
		auto RHISubmitCommands() -> void { RHISubmitCommandLists(RHIFinalizePendingCommands()); }
		// Return the native prefix that must be submitted before the corresponding backend operation.
		// An empty result requires no submission at that boundary.
		virtual auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		virtual auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		virtual auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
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
		// A null result leaves the parent untouched so the executor can begin a serial pass.
		virtual auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo&, FName)
			-> std::unique_ptr<FRHIParallelRenderPassState> { return {}; }
		virtual auto RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
			std::span<std::unique_ptr<IRHIPlatformRenderPassChild>>) -> void { require(false); }

	};
}
