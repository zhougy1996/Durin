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

	namespace RHIValidation
	{
#if !ENABLE_RHI_VALIDATION
		inline constexpr bool IsEnabled() { return false; }
#else
		RHI_API bool IsEnabled();

		struct FBufferUse
		{
			TRefCountPtr<const FRHIBuffer> Buffer;
			uint64 Offset, Size;
			ERHIAccess Access;
			EAccessCheck Mode = EAccessCheck::Exact;
		};
		struct FTextureUse
		{
			TRefCountPtr<const FRHITexture> Texture;
			FRHITextureSubresourceRange Range;
			ERHIAccess Access;
			EAccessCheck Mode = EAccessCheck::Exact;
		};
		using FUse = std::variant<FBufferUse, FTextureUse>;
		struct FDiagnostic
		{
			const char* Operation = nullptr; // Static command name, safe across deferred replay.
			FName Pass;
		};
		struct FOperation
		{
			FUse Use;
			ERHIPipeline Pipeline;
			uint32 CopyRegion = UINT32_MAX;
			FDiagnostic Diagnostic{};
			RHI_API auto Validate() const -> std::expected<void, std::string>;
			RHI_API void Replay() const;
		};

		class FTracker
		{
		public:
			void AddOp(FOperation Op) { CurrentList.push_back(std::move(Op)); }
			auto Finalize() -> std::vector<FOperation> { return std::exchange(CurrentList, {}); }
		private:
			std::vector<FOperation> CurrentList;
		};

		RHI_API void Replay(std::vector<FOperation>& Ops);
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
#if ENABLE_RHI_VALIDATION
		std::vector<RHIValidation::FOperation> Validation;
#endif
	};

	// Owns a sealed prefix of queue work, including waits, signals and native storage.
	struct IRHIPlatformCommandBatch
	{
		virtual ~IRHIPlatformCommandBatch() = default;
#if ENABLE_RHI_VALIDATION
		std::vector<RHIValidation::FOperation> Validation;
#endif
	};

	// Device-owned ordered consumer. Submit takes only the detached prefix it receives.
	struct IRHICommandSubmission
	{
		virtual ~IRHICommandSubmission() = default;
		// Deferred handoff preserves queue order without submitting to the GPU.
		virtual auto Enqueue(std::unique_ptr<IRHIPlatformCommandBatch>) -> void { require(false); }
		virtual auto Submit(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void = 0;
	};

	// Commands shared by graphics and compute execution.
	class IRHIComputeContext
	{
		friend class FRHICommandListBase;
	protected:
		ERHIPipeline ExecutingPipeline = ERHIPipeline::Graphics;
#if ENABLE_RHI_VALIDATION
		std::unique_ptr<RHIValidation::FTracker> ValidationTracker;
		RHIValidation::FDiagnostic ValidationDiagnostic;
		RHI_API void ValidateAccess(RHIValidation::FUse Use, uint32 CopyRegion = UINT32_MAX);
#endif
		static void PublishTrackedAccess(const FRHITrackedAccessInfo& Info) { Info.Resource->SetTrackedAccess(Info); }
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
		virtual void RHITransition(std::span<const FRHITransitionInfo> Infos) = 0;
		virtual RHI_API void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos);
		virtual auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void
		{ requiref(false, "This RHI context does not support transient aliasing."); }
		virtual auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void {}
		virtual auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void
		{
			RHITransition(Transition->GetResolvedInfos());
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
#if ENABLE_RHI_VALIDATION
		friend class FValidationContext;
		// Serial contexts own their wrapper. Independent wrappers own their encoder.
		IRHICommandContext* WrappedContext = nullptr;
		IRHICommandContext* WrappingContext = nullptr;
		// Destroy the serial wrapper while its link is still alive.
		std::unique_ptr<IRHICommandContext> ValidationContext;
#endif
	protected:
		bool HasValidationContext() const
		{
			return &GetHighestLevelContext() != this;
		}

#if ENABLE_RHI_VALIDATION
		// The native encoder drains its tracker after the wrapper is detached.
		bool bDeferValidation = false;

		void ValidateBufferAccess(const FRHIBuffer* Buffer, uint64 Offset, uint64 Size, ERHIAccess Access,
			RHIValidation::EAccessCheck Mode = RHIValidation::EAccessCheck::Exact, uint32 CopyRegion = UINT32_MAX)
		{
			if (HasValidationContext())
				ValidateAccess(RHIValidation::FBufferUse{TRefCountPtr<const FRHIBuffer>(Buffer->GetValidationBacking()),
					Offset, Size, Access, Mode}, CopyRegion);
		}

		void ValidateTextureAccess(const FRHITexture* Texture, FRHITextureSubresourceRange Range, ERHIAccess Access,
			RHIValidation::EAccessCheck Mode = RHIValidation::EAccessCheck::Exact, uint32 CopyRegion = UINT32_MAX)
		{
			if (HasValidationContext())
				ValidateAccess(RHIValidation::FTextureUse{TRefCountPtr<const FRHITexture>(Texture),
					Range, Access, Mode}, CopyRegion);
		}
#endif
	public:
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
		// Seal only this encoder, preserving the logical submission and other queue tails.
		virtual auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		// Seal the complete pending prefix on the replay owner. A null batch represents no work.
		virtual auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> = 0;
		virtual auto RHIGetCommandSubmission() -> IRHICommandSubmission& = 0;
		auto RHISubmitCommands(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void
		{
			if (Batch) RHIGetCommandSubmission().Submit(std::move(Batch));
		}
		auto RHISubmitCommands() -> void { RHISubmitCommands(RHIFinalizePendingCommands()); }
		// Return the native prefix that must be submitted before the corresponding backend operation.
		// An empty result requires no submission at that boundary.
		virtual auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		virtual auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> { return {}; }
		// EndFrame is a submission boundary. Backends may attach their frame retirement signal here.
		virtual auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> { return RHIFinalizePendingCommands(); }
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
