#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIContext.h"
#include "VulkanMemory.h"
#include "VulkanTransferArena.h"
#include "Backend/RHIDynamicBufferWrite.h"

namespace Durin::VulkanRHI
{
	struct FVulkanParallelRenderPassState;
	class FVulkanDynamicRHI;
	class FVulkanDevice;
	class FVulkanQueue;
	class FVulkanGraphicsPipelineState;
	class FVulkanCommandBufferManager;
	class FVulkanCommandBuffer;
	class FVulkanCommandBufferPool;
	using FVulkanCompletionToken = uint64;
	class FVulkanSemaphore;
	class FVulkanPayload;
	class FVulkanPendingGraphicsState;
	class FVulkanPendingComputeState;
	class FVulkanComputePipelineState;
	class FVulkanTexture;
	class FVulkanGPUTimingQuery;
	class FVulkanQueueTransfer;
	class FVulkanRenderPass;
	class FVulkanFramebuffer;

	// Translates backend-neutral command-list operations into Vulkan command recording.
	class FVulkanCommandListContext : public IRHICommandContext
	{
	public:
		FVulkanCommandListContext(FVulkanDynamicRHI* InRHI, FVulkanDevice& InDevice, FVulkanQueue* InQueue);

		~FVulkanCommandListContext() override;
		auto RHIAcquirePrimaryContext() -> std::unique_ptr<IRHICommandContext> override;
		auto RHICanTranslatePrimary(const FRHIRenderPassInfo* Pass) const -> bool override;
		auto RHIAcquireIndependentPrimary(std::span<const FRHIRenderPassInfo* const> Passes) -> std::unique_ptr<IRHICommandContext> override;
		auto RHIFinalizePrimaryTranslation() -> std::unique_ptr<IRHIPlatformCommandBatch> override;
		auto RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override;
		auto RHIGetQueueContext(FRHIQueueId Id) -> IRHICommandContext* override;
		auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override;
		auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override;
		auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override;
		auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override;
		auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override;
		VULKANRHI_API auto ReleaseQueueOwnership(const std::shared_ptr<FVulkanQueueTransfer>& Transfer) -> void;
		VULKANRHI_API auto AcquireQueueOwnership(const std::shared_ptr<FVulkanQueueTransfer>& Transfer) -> void;

		auto RHISetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void override;

		auto RHISetScissor(float MinX, float MinY, float Width, float Height) -> void override;
		auto RHISetDepthBias(float ConstantFactor, float Clamp,
			float SlopeFactor) -> void override;

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override;

		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override;
		auto RHISubmitCommandLists(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override;

		auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override;
		auto RHIFinalizeForPresent(FRHIViewport* Viewport) -> std::unique_ptr<IRHIPlatformCommandBatch> override;
		auto RHIEndFrame() -> void override;
		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override;
		auto RHIEndDiagnosticRegion() -> void override;
		auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override;
		auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override;

		auto RHIBeginRenderPass(const FRHIRenderPassInfo& RenderPassInfo, FName Name) -> void override;

		auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name) -> std::unique_ptr<FRHIParallelRenderPassState> override;
		auto RHIEndParallelRenderPass(FRHIParallelRenderPassState&, std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void override;
		auto RHIEndRenderPass() -> void override;

#ifdef __APPLE__
		auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override;
#endif
		auto RHIBeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetRHI) -> void override;

		auto RHIEndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void override;

		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& GraphicsPipelineState) -> void override;
		auto RHISetComputePipelineState(FRHIComputePipelineState& ComputePipelineState) -> void override;

		auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* InVertexBuffer, uint32 Offset) -> void override;

		auto RHIBindIndexBuffer(FRHIBuffer* InIndexBuffer, uint32 Offset) -> void override;

		auto RHITransitionBuffers(std::span<const FRHIBufferTransition> Transitions) -> void override;

		auto RHITransitionTextures(std::span<const FRHITextureTransition> Transitions) -> void override;
		auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override;
		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override;
		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override;
		auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void override;
		auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override;
		auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override;
		auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void override;

		auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void override;

		auto RHIInitializeTexture(FRHITexture* Texture) -> void override;

		auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void override;
		auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex,
			const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch,
			uint32 SourceDepthPitch, FByteView SourceData) -> void override;

		auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override;
		auto RHIEnqueueTextureReadback(FRHITexture* Texture, uint32 MipIndex,
			uint32 ArraySlice, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override;
		auto RHIPollReadbacks() -> void override;
		auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override;
		auto RHIEnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override;
		// Refuses arena pressure instead of waiting for an older GPU submission.
		auto TryAcquireReadbackRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange;
		auto RetainReadback(FVulkanTransferRange Range,
			std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void;



		auto RHIBlockUntilGPUIdle() -> void override;

		auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override;

		auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override;

		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override;

		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override;
		auto RHIDrawIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override;
		auto RHIDrawIndexedIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override;
		auto RHIDispatch(uint32 GroupCountX, uint32 GroupCountY,
			uint32 GroupCountZ) -> void override;
		auto RHIDispatchIndirect(FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void override;

		VULKANRHI_API auto GetCommandBuffer() -> FVulkanCommandBuffer*;

		auto RHISetShaderUniformBuffer(FRHIShader* InShader, uint32 SetIndex, uint32 BindIndex, FRHIBuffer* InUniformBuffer) -> void;

		auto AddWaitSemaphore(vk::PipelineStageFlags InWaitFlag, FVulkanSemaphore* InWaitSemaphore) -> void;

		auto AddWaitSemaphores(vk::PipelineStageFlags InWaitFlag, std::span<FVulkanSemaphore*> InWaitSemaphores) -> void;

		auto AddSignalSemaphore(FVulkanSemaphore* InSignalSemaphore) -> void;

		auto AddSignalSemaphores(std::span<FVulkanSemaphore*> InSignalSemaphores) -> void;

		auto GetQueue() const -> FVulkanQueue* { return Queue; }

		auto NotifyDeleted_Image(vk::Image Image) -> void;

		auto NotifyDeleted_GraphicsPipeline(
			FVulkanGraphicsPipelineState* PipelineState) -> void;
		auto NotifyDeleted_ComputePipeline(
			FVulkanComputePipelineState* PipelineState) -> void;

		// Seals and transfers ownership; native submission is coordinator-owned.
		VULKANRHI_API auto Finalize() -> std::unique_ptr<FVulkanPayload>;
		auto HasPendingCommands() const -> bool { return !Payloads.empty(); }
		VULKANRHI_API auto RetainAllocation(const std::shared_ptr<void>& Owner) -> void;
		auto RetainWriteRange(const std::shared_ptr<FRHIDynamicBufferWriteRange>& Range) -> void;
		auto RefreshBufferBindings(FRHIBuffer* LogicalBuffer) -> void;
		auto AcquireSynchronousReadbackRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange;
		auto AcquireUploadRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange;

	protected:
		FVulkanCommandListContext(FVulkanDynamicRHI* InRHI, FVulkanDevice& InDevice, FVulkanQueue* InQueue,
			vk::CommandBufferLevel Level, bool bIndependent = false);
		auto BeginRenderPass(const FRHIRenderPassInfo& Info, FName Name, FVulkanParallelRenderPassState* Parallel) -> void;
		auto RestoreCommandBufferState(FVulkanCommandBuffer& Commands, FVulkanPayload& Payload) -> void;
		auto CheckRecordingThread() const -> void;
		FVulkanCommandBuffer* Secondary = nullptr;
		FRHIGPUSyncPointRef ParentSignal;
		FRHIGPUSyncPointRef FrameEndSignal;
		std::unordered_set<std::shared_ptr<void>> SecondaryAllocations;
		auto ValidateDrawBindings(uint32 VertexCount, uint32 InstanceCount,
			uint32 FirstVertex, uint32 FirstInstance, bool bIndexed) const -> void;
		auto PrepareNewCommandBuffer(FVulkanPayload& InPayload) -> void;

		auto GetPayload() -> FVulkanPayload&;

		FVulkanDynamicRHI* RHI = nullptr;

		FVulkanDevice& Device;

		FVulkanQueue* Queue = nullptr;

		// A finite list owns one encoder for each physical queue it actually touches.
		FVulkanCommandListContext* PrimaryParent = nullptr;
		FVulkanCommandListContext* TranslationRoot = nullptr;
		std::unique_ptr<FVulkanCommandListContext> OtherPrimary;
		auto AcquirePrimary(FVulkanCommandListContext* Root) -> std::unique_ptr<FVulkanCommandListContext>;
		auto ResolveTranslationQueue(FRHIQueueId Id) -> FVulkanCommandListContext*;

		FVulkanCommandBufferPool* Pool; // Exclusively borrowed from Queue.
		bool bIndependentPrimary = false;
		struct FPreparedPass
		{
			const FRHIRenderPassInfo* Info;
			FVulkanRenderPass* RenderPass;
			FVulkanFramebuffer* Framebuffer;
		};
		std::vector<FPreparedPass> PreparedPasses;
		size_t NextPreparedPass = 0;

		std::unique_ptr<FVulkanPendingGraphicsState> PendingGfxState;
		std::unique_ptr<FVulkanPendingComputeState> PendingComputeState;
		struct FPushConstantWord
		{
			EShaderStageFlags Stages;
			uint32 Offset;
			std::array<std::byte, 4> Data;
		};
		std::vector<FPushConstantWord> GraphicsPushConstants;
		std::vector<FPushConstantWord> ComputePushConstants;

		struct FBoundVertexBuffer
		{
			TRefCountPtr<FRHIBuffer> Buffer;
			uint32 Offset = 0;
			std::shared_ptr<FRHIDynamicBufferWriteRange> WriteRange;
			TRefCountPtr<FRHIBuffer> LogicalBuffer;
		};
		std::unordered_map<uint32, FBoundVertexBuffer> BoundVertexBuffers;
		TRefCountPtr<FRHIBuffer> BoundIndexBuffer;
		uint32 BoundIndexBufferOffset = 0;
		std::shared_ptr<FRHIDynamicBufferWriteRange> BoundIndexWriteRange;
		TRefCountPtr<FRHIBuffer> BoundLogicalIndexBuffer;

		std::vector<FVulkanPayload*> Payloads;
		std::shared_ptr<void> ReplayStorageOwner;
		bool bInsideGPUSubmission = false;
		std::vector<std::string> DiagnosticRegions;
		std::vector<FRHIGPUTimingQuery*> ActiveTimingQueries;
		// Own recorded intervals until submission transfers them to the timing
		// manager; the caller may release its query after recording ends.
		std::vector<TRefCountPtr<FVulkanGPUTimingQuery>> PendingTimingQueries;

		struct FPendingAttachmentState
		{
			FVulkanTexture* Texture = nullptr;
			FRHITextureSubresourceRange Range{};
			ERHIAccess FinalAccess = ERHIAccess::None;
		};

		std::vector<FPendingAttachmentState> PendingAttachmentStates;
		struct FPendingReadback
		{
			FVulkanTransferRange Range;
			std::shared_ptr<RHIPrivate::FReadbackState> Request;
		};
		std::vector<FPendingReadback> PendingReadbacks;
	};
}
