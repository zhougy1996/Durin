#include "VulkanContext.h"

#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"

#include "RHIResources.h"
#include "RHITransition.h"

#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanDescriptorSets.h"
#include "VulkanDiagnostics.h"
#include "VulkanCommandBuffer.h"
#include "VulkanGPUTiming.h"
#include "VulkanPipeline.h"
#include "VulkanPendingState.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanViewport.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "VulkanRHIPrivate.h"
#include "VulkanResourceState.h"
#include "VulkanView.h"
#include "VulkanTransition.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		struct FVulkanBarrierSet final
		{
			std::vector<vk::BufferMemoryBarrier2> Buffers;
			std::vector<vk::ImageMemoryBarrier2> Images;
		};

		// Read mutable state only on the ordered replay path. The exact access
		// mask is already the complete source, even when contents are discarded.
		void PrepareBufferBarriers(std::span<const FRHITransitionInfo> Transitions, auto Emit)
		{
			for (const auto& Entry : Transitions)
			{
				if (!Entry.Buffer) continue;
				auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
				const auto Source = MapVulkanResourceState(Entry.ExpectedBefore);
				Emit(FVulkanBufferBarrier{Buffer->GetHandle(), Buffer->GetBackingOffset(),
					Buffer->GetSize(), Source, MapVulkanResourceState(Entry.RequiredAfter)});
			}
		}

		void PrepareImageBarriers(std::span<const FRHITransitionInfo> Transitions, auto Emit)
		{
			for (const auto& Entry : Transitions)
			{
				if (!Entry.Texture) continue;
				auto* Texture = static_cast<FVulkanTexture*>(Entry.Texture);
				const bool Discard = Entry.bDiscardTextureContents || Entry.ExpectedBefore == ERHIAccess::Discard;
				auto Source = MapVulkanResourceState(Entry.ExpectedBefore);
				auto Destination = MapVulkanResourceState(Entry.RequiredAfter);
				Source.Layout = FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout);
				Destination.Layout = FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout);
				Emit(FVulkanImageBarrier{Texture->Image, Entry.Range, Source, Destination, Discard});
			}
		}

		auto BuildBarrierSet(const FVulkanTransitionBatch& Batch) -> FVulkanBarrierSet
		{
			FVulkanBarrierSet Result;
			Result.Buffers.reserve(Batch.Infos.size());
			PrepareBufferBarriers(Batch.Infos,
				[&](const FVulkanBufferBarrier& Input) { Result.Buffers.push_back(Input.EncodeSync2()); });
			Result.Images.reserve(Batch.Infos.size());
			PrepareImageBarriers(Batch.Infos,
				[&](const FVulkanImageBarrier& Input) { Result.Images.push_back(Input.EncodeSync2()); });
			return Result;
		}
	}
	namespace
	{
		auto ValidateAttachment(FVulkanCommandListContext& Context, const FRHIAttachmentLayout& Layout, FRHITexture* Texture, const std::optional<FRHITextureSubresourceRange>& Selection, FIntPoint Extent, const char* Label,
			ERHIAccess Expected = ERHIAccess::ColorAttachmentReadWrite) -> void
		{
			checkf(Texture != nullptr, "{} attachment texture is null.", Label);
			checkf(Texture->GetFormat() == Layout.Format, "{} attachment format does not match the render target layout.", Label);
			checkf(Texture->GetNumSamples() == Layout.NumSamples, "{} attachment sample count does not match the render target layout.", Label);
			checkf(GetAttachmentExtent(Texture, Selection) == Extent, "{} attachment extent does not match the render pass extent.", Label);
			const auto Usage = Expected == ERHIAccess::ColorAttachmentReadWrite
				? ERHITextureViewUsage::ColorAttachment : ERHITextureViewUsage::DepthStencilAttachment;
			auto Desc = MakeDefaultTextureViewDesc(*Texture, Usage);
			if (Selection) Desc.Range = *Selection;
			check(IsTextureViewDescValid(Texture, Desc));
			Context.UseTextureRange(static_cast<FVulkanTexture*>(Texture), Desc.Range);
		}

		auto ValidateRenderPassInfo(FVulkanCommandListContext& Context, const FRHIRenderPassInfo& Info) -> void
		{
			const auto& Layout = Info.RenderTargetLayout;
			checkf(Layout.IsValid(), "Render target layout is invalid.");
			checkf(Layout.NumColorRenderTargets <= MaxSimultaneousRenderTargets, "Render pass color attachment count exceeds the RHI limit.");
			checkf(Layout.NumColorRenderTargets > 0 || Layout.bHasDepthStencil, "Render pass must contain at least one attachment.");
			const auto Extent = Layout.NumColorRenderTargets > 0
				? GetAttachmentExtent(Info.ColorRenderTargets[0], Info.ColorRenderTargetRanges[0])
				: GetAttachmentExtent(Info.DepthStencilRenderTarget, Info.DepthStencilRange);
			uint8 RasterSamples = 0;
			for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			{
				const auto& Color = Layout.ColorAttachments[Index];
				ValidateAttachment(Context, Color.RenderTarget, Info.ColorRenderTargets[Index], Info.ColorRenderTargetRanges[Index], Extent, "Color");
				RasterSamples = RasterSamples == 0 ? Color.RenderTarget.NumSamples : RasterSamples;
				checkf(RasterSamples == Color.RenderTarget.NumSamples, "All primary render attachments must use the same sample count.");
				if (Color.bHasResolveTarget)
				{
					ValidateAttachment(Context, Color.ResolveTarget, Info.ColorResolveTargets[Index], Info.ColorResolveTargetRanges[Index], Extent, "Resolve");
					checkf(Color.RenderTarget.NumSamples > 1, "Resolve attachments require a multisampled color attachment.");
					checkf(Color.ResolveTarget.NumSamples == 1, "Resolve attachments must be single-sampled.");
					checkf(Color.ResolveTarget.Format == Color.RenderTarget.Format, "Resolve and color attachment formats must match.");
				}
				else
				{
					checkf(Info.ColorResolveTargets[Index] == nullptr, "A resolve texture was bound without a resolve attachment layout.");
				}
			}
			if (Layout.bHasDepthStencil)
			{
				ValidateAttachment(Context, Layout.DepthStencilAttachment, Info.DepthStencilRenderTarget, Info.DepthStencilRange, Extent, "Depth/stencil", Layout.DepthStencilAccess);
				RasterSamples = RasterSamples == 0 ? Layout.DepthStencilAttachment.NumSamples : RasterSamples;
				checkf(RasterSamples == Layout.DepthStencilAttachment.NumSamples, "Depth and color attachments must use the same sample count.");
			}
			else
			{
				checkf(Info.DepthStencilRenderTarget == nullptr, "A depth/stencil texture was bound without a depth/stencil layout.");
			}
		}
	}
	struct FVulkanParallelRenderPassState final : FRHIParallelRenderPassState
	{
		vk::CommandBufferInheritanceInfo Inheritance;
		FVulkanQueue* Queue = nullptr;
		FRHIGPUSyncPointRef Signal;
	};

	// The parent payload retains only the recorded secondary and its GPU dependencies.
	struct FVulkanRenderPassChild final : IRHIPlatformRenderPassChild
	{
		FVulkanRecordedAccess RecordedAccess;
		FVulkanCommandBuffer* Commands = nullptr;
		std::unordered_set<std::shared_ptr<void>> Allocations;
		explicit FVulkanRenderPassChild(FVulkanQueue& InQueue) : Queue(InQueue) {}
		FVulkanQueue& Queue;
		FVulkanDescriptorPoolSetContainer* DescriptorPools = nullptr;

		~FVulkanRenderPassChild() override
		{
			if (Commands) Commands->Retire();
			if (DescriptorPools)
				Queue.GetDevice().GetDescriptorPoolsManager().ReleasePoolSet(*DescriptorPools);
		}
	};

	auto FVulkanDynamicRHI::RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource> Parameters) const -> bool
	{
		// Swapchain descriptors may resolve an acquired image.
		for (const auto& Parameter : Parameters)
		{
			if (!Parameter.Resource) continue;
			const FRHITexture* Texture = nullptr;
			if (Parameter.Resource->GetResourceType() == ERHIResourceType::Texture)
				Texture = static_cast<FRHITexture*>(Parameter.Resource);
			else if (IsShaderView(Parameter.Resource->GetResourceType()))
			{
				const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
				if (!View->GetDesc().IsBuffer()) Texture = View->GetTexture();
			}
			if (Texture && static_cast<const FVulkanTexture*>(Texture)->HasExternalBacking()) return false;
		}
		return true;
	}

	auto FVulkanDynamicRHI::RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) noexcept -> FRecordingContext
	{
		const auto& Native = static_cast<const FVulkanParallelRenderPassState&>(Pass);
		std::unique_ptr<FVulkanCommandListContext> Context(new FVulkanCommandListContext(
			this, *Device, Native.Queue, vk::CommandBufferLevel::eSecondary));
		Context->ParentSignal = Native.Signal;
		Context->Inheritance = Native.Inheritance;
		return FRecordingContext(std::move(Context));
	}

	FVulkanCommandListContext::FVulkanCommandListContext(FVulkanDynamicRHI* InRHI, FVulkanDevice& InDevice, FVulkanQueue* InQueue)
		: FVulkanCommandListContext(InRHI, InDevice, InQueue, vk::CommandBufferLevel::ePrimary)
	{
	}

	FVulkanCommandListContext::FVulkanCommandListContext(FVulkanDynamicRHI* InRHI, FVulkanDevice& InDevice,
		FVulkanQueue* InQueue, vk::CommandBufferLevel Level, bool bIndependent)
		: RHI(InRHI)
		, Device(InDevice)
		, Queue(InQueue)
		, bIndependentPrimary(bIndependent)
		, PendingGfxState(std::make_unique<FVulkanPendingGraphicsState>(InDevice))
		, PendingComputeState(std::make_unique<FVulkanPendingComputeState>(InDevice))
	{
		// Direct queue operations may run before a command list binds its logical pipeline.
		if (InQueue != Device.GetGraphicsQueue() && InQueue == Device.GetComputeQueue())
			ExecutingPipeline = ERHIPipeline::AsyncCompute;
		if (bIndependent || Level == vk::CommandBufferLevel::eSecondary)
		{
			require(IsExecutingRHICommands());
		}
		else CheckRHIExecutionThread();
	}

	FVulkanCommandListContext::~FVulkanCommandListContext()
	{
		// Closed worker encoders no longer own queue operations or pending submissions.
		if ((Inheritance || bIndependentPrimary) && !Secondary && !ActivePayload)
		{
			require(PendingReadbacks.empty() && PendingTimingQueries.empty());
			if (Pool) Queue->ReleaseCommandBufferPool(*Pool);
			return;
		}
		CheckRHIExecutionThread();
		for (auto& Readback : PendingReadbacks)
		{
			Readback.Request->Fail();
			Readback.Range.Retire();
		}
		PendingReadbacks.clear();
		for (auto& Snapshot : Snapshots) Snapshot.Request->Fail();
		Snapshots.clear();
		// Submitted payloads moved to the completion tracker. Only detached,
		// unsubmitted recordings remain here when the device stops this context.
		ActivePayload.reset();
		if (!PendingTimingQueries.empty()) Device.GetGPUTimingManager().Discard(PendingTimingQueries);
		PendingGfxState.reset();
		PendingComputeState.reset();
		if (Secondary) Secondary->Retire();
		if (CurrentDescriptorPoolSetContainer) Device.GetDescriptorPoolsManager().ReleasePoolSet(*CurrentDescriptorPoolSetContainer);
		if (Pool) Queue->ReleaseCommandBufferPool(*Pool);
	}

	auto FVulkanCommandListContext::CheckRecordingThread() const -> void
	{
		if (Inheritance || bIndependentPrimary) require(IsExecutingRHICommands());
		else CheckRHIExecutionThread();
	}

	void FVulkanCommandListContext::RHISetReplayResourceView(
		std::shared_ptr<void> Owner, const FRHIReplayResourceView* View)
	{
		CheckRecordingThread();
		// A secondary has a single parent payload. Its recorded access
		// pointers must also survive until the parent collects the result.
		if (Inheritance) return RHISetReplayStorageOwner(std::move(Owner));
		ReplayView = View;
	}

	auto FVulkanCommandListContext::RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void
	{
		CheckRecordingThread();
		if (Inheritance)
		{
			if (Owner) SecondaryAllocations.insert(std::move(Owner));
			return;
		}
		ReplayStorageOwner = std::move(Owner);
		// Attach to an open payload now. GetPayload attaches this owner to later native work.
		// Installing a GPU resource lease alone must not reserve a queue signal.
		if (ReplayStorageOwner && HasPendingCommands() && (bIndependentPrimary || !Queue->HasFailed())) CurrentPayload();
	}

	auto FVulkanDynamicRHI::RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> FRecordingContext
	{
		require(IsSingleRHIPipeline(Pipeline));
		auto* Queue = Pipeline == ERHIPipeline::AsyncCompute ? Device->GetComputeQueue() : Device->GetGraphicsQueue();
		require(Queue);
		return FRecordingContext(std::unique_ptr<FVulkanCommandListContext>(new FVulkanCommandListContext(
			this, *Device, Queue, vk::CommandBufferLevel::ePrimary, true)));
	}

	auto FVulkanDynamicRHI::RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult
	{
		FRHIFinalizeContextsResult Result;
		if (Args.bRenderPassChild)
		{
			require(Args.Graphics.Native && !Args.AsyncCompute.Native);
			auto& Context = static_cast<FVulkanCommandListContext&>(*Args.Graphics.Native);
			Context.CheckRecordingThread();
			require(Context.Inheritance);
			if (Context.Secondary) Context.Secondary->End();
			auto Child = std::make_unique<FVulkanRenderPassChild>(*Context.Queue);
			Child->RecordedAccess = std::move(Context.RecordedAccess);
			Context.TypedDescriptorPoolSets.clear();
			Child->DescriptorPools = std::exchange(Context.CurrentDescriptorPoolSetContainer, nullptr);
			Child->Allocations = std::move(Context.SecondaryAllocations);
			Child->Commands = std::exchange(Context.Secondary, nullptr);
			Result.RenderPassChild = std::move(Child);
			Args.Graphics.Native.reset();
			return Result;
		}

		auto Finalize = [](FRecordingContext& Slot) -> std::unique_ptr<IRHIPlatformCommandBatch>
		{
			auto Encoder = std::move(Slot.Native);
			if (!Encoder) return {};
			auto& Context = static_cast<FVulkanCommandListContext&>(*Encoder);
			Context.CheckRecordingThread();
			require(Context.bIndependentPrimary);
			return Context.RHIFinalizeLocalCommands();
		};
		Result.Graphics = Finalize(Args.Graphics);
		Result.AsyncCompute = Finalize(Args.AsyncCompute);
		return Result;
	}

	auto FVulkanCommandListContext::RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRecordingThread();
		if (!bIndependentPrimary) return RHIFinalizePendingCommands();
		if (!HasPendingCommands()) return {};
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
		Payloads.push_back(Finalize());
		auto Batch = std::make_unique<FVulkanPlatformCommandBatch>(std::move(Payloads));
		Batch->Family = Queue->GetFamilyIndex();
		Batch->RecordedAccess = std::move(RecordedAccess);
		return Batch;
	}

	auto FVulkanCommandListContext::RHIGetQueueContext(FRHIQueueId Id) -> IRHICommandContext*
	{
		CheckRHIExecutionThread();
		auto* Target = Device.GetQueueContext(Id);
		require(Target);
		if (Target != this)
		{
			requiref(DiagnosticRegions.empty() && ActiveTimingQueries.empty(),
				"Diagnostic and timing intervals must close before changing physical queues.");
			if (HasPendingCommands()) Device.GetSubmissionCoordinator().EnqueueContext(*this);
		}
		return Target;
	}

	auto FVulkanCommandListContext::RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void
	{
		CheckRHIExecutionThread();
		requiref(!bInsideGPUSubmission, "GPU submissions cannot nest.");
		requiref(Desc.Queue == Queue->GetId(),
			"GPU submission queue must match its recording context.");
		// Same-queue dependencies use FIFO execution and the recorded resource barriers.
		// Logical batches can share one native payload without extra CPU or GPU waits.
		CurrentPayload();
		bInsideGPUSubmission = true;
	}

	auto FVulkanCommandListContext::RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void
	{
		CheckRHIExecutionThread();
		requiref(bInsideGPUSubmission, "GPU submission end requires a matching begin.");
		if (Queue != Device.GetGraphicsQueue())
			requiref(DiagnosticRegions.empty() && ActiveTimingQueries.empty(),
				"Diagnostic and timing intervals must close before returning to graphics.");
		requiref(CurrentPayload().AddSyncPoint(Signal),
			"GPU submission signal must be unassociated and live.");
		bInsideGPUSubmission = false;
		if (Device.GetQueueCapabilities().Queues.size() > 1)
			Device.GetSubmissionCoordinator().EnqueueContext(*this);
		// Publish completed feedback while later graph batches are still replaying.
		RHIPollReadbacks();
	}

	auto FVulkanCommandListContext::RHISetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ) -> void
	{
		CheckRecordingThread();
		PendingGfxState->SetViewport(MinX, MinY, MinZ, MaxX, MaxY, MaxZ);
	}

	auto FVulkanCommandListContext::RHISetScissor(float MinX, float MinY, float Width, float Height) -> void
	{
		CheckRecordingThread();
		PendingGfxState->SetScissor(MinX, MinY, Width, Height);
	}

	auto FVulkanCommandListContext::RHISetDepthBias(float ConstantFactor,
		float Clamp, float SlopeFactor) -> void
	{
		CheckRecordingThread();
		PendingGfxState->SetDepthBias(ConstantFactor, Clamp, SlopeFactor);
	}

	auto FVulkanCommandListContext::RHIBeginFrame(
		const FRHIBeginFrameArgs&) -> void
	{
		CheckRHIExecutionThread();
		RHIPollReadbacks();
		Device.GetPipelineManager().TrimUnusedPipelineStates();
	}

	auto FVulkanCommandListContext::RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRHIExecutionThread();
		return Device.GetSubmissionCoordinator().FinalizePendingContexts(this);
	}

	auto FVulkanCommandListContext::RHIGetCommandSubmission() -> IRHICommandSubmission&
	{
		return Device.GetSubmissionCoordinator();
	}

	auto FVulkanCommandListContext::RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRHIExecutionThread();
		// Only the graphics point paces frame reuse. Resource retirement retains its multi-queue prerequisites.
		CurrentPayload().bRequiresSignal = true;
		FrameEndSignal = CurrentPayload().GetSyncPoint();
		return RHIFinalizePendingCommands();
	}

	auto FVulkanCommandListContext::RHIEndFrame() -> void
	{
		CheckRHIExecutionThread();
		FRHIRetirementPrerequisites FrameUses;
		require(FrameUses.Add(FrameEndSignal));
		Device.GetCurrentFrame().SetRetirementUses(std::move(FrameUses));
		FrameEndSignal = {};
	}

	auto FVulkanCommandListContext::RHIBeginDiagnosticRegion(
		std::string_view Name) -> void
	{
		CheckRHIExecutionThread();
		GetCommandBuffer()->BeginDiagnosticRegion(Name);
		DiagnosticRegions.emplace_back(Name);
	}

	auto FVulkanCommandListContext::RHIEndDiagnosticRegion() -> void
	{
		CheckRHIExecutionThread();
		require(!DiagnosticRegions.empty());
		GetCommandBuffer()->EndDiagnosticRegion();
		DiagnosticRegions.pop_back();
	}

	auto FVulkanCommandListContext::RHIBeginGPUTimingQuery(
		FRHIGPUTimingQuery* Query) -> void
	{
		Device.GetGPUTimingManager().Begin(*Queue, *GetCommandBuffer(),
			*static_cast<FVulkanGPUTimingQuery*>(Query));
		ActiveTimingQueries.push_back(Query);
	}

	auto FVulkanCommandListContext::RHIEndGPUTimingQuery(
		FRHIGPUTimingQuery* Query) -> void
	{
		auto* VulkanQuery = static_cast<FVulkanGPUTimingQuery*>(Query);
		Device.GetGPUTimingManager().End(*Queue, *GetCommandBuffer(), *VulkanQuery);
		std::erase(ActiveTimingQueries, Query);
		PendingTimingQueries.emplace_back(VulkanQuery);
	}

	auto FVulkanCommandListContext::RHIBeginRenderPass(const FRHIRenderPassInfo& RenderPassInfo, FName DebugName) -> void
	{
		BeginRenderPass(RenderPassInfo, DebugName, nullptr);
	}

	auto FVulkanCommandListContext::RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
		-> std::unique_ptr<FRHIParallelRenderPassState>
	{
		auto Pass = std::make_unique<FVulkanParallelRenderPassState>();
		BeginRenderPass(Info, Name, Pass.get());
		return Pass;
	}

	auto FVulkanCommandListContext::BeginRenderPass(const FRHIRenderPassInfo& RenderPassInfo, FName DebugName,
		FVulkanParallelRenderPassState* Parallel) -> void
	{
		CheckRecordingThread();
		ValidateRenderPassInfo(*this, RenderPassInfo);
		// Pass names are deliberately excluded from render-pass identity and only annotate GPU work.
		FVulkanRenderPassManager& RenderPassManager = Device.GetRenderPassManager();
		FVulkanRenderPass* RenderPass = RenderPassManager.GetOrCreateRenderPass(RenderPassInfo.RenderTargetLayout);
		FVulkanFramebuffer* Framebuffer = RenderPassManager.GetOrCreateFramebuffer(RenderPassInfo, *RenderPass);
		if (Parallel)
		{
			Parallel->Inheritance.setRenderPass(RenderPass->GetHandle()).setSubpass(0).setFramebuffer(Framebuffer->GetHandle());
			Parallel->Queue = Queue;
			Parallel->Signal = GetPayload().GetSyncPoint();
		}
		RenderPassManager.BeginRenderPass(*this, RenderPassInfo, RenderPass, Framebuffer, DebugName,
			Parallel ? vk::SubpassContents::eSecondaryCommandBuffers : vk::SubpassContents::eInline);
	}

	auto FVulkanCommandListContext::RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
		std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void
	{
		auto& Payload = GetPayload();
		auto* Primary = GetCommandBuffer();
		std::vector<vk::CommandBuffer> Handles;
		try
		{
			// Check all siblings before accepting the first. The parent owns their queue.
			const auto Family = Queue->GetFamilyIndex();
			for (const auto& Result : Children)
			{
				const auto& Child = static_cast<const FVulkanRenderPassChild&>(*Result);
				const auto Valid = Child.RecordedAccess.ValidateOwnership(Family);
				requiref(Valid, "{}", Valid.error());
			}
			Handles.reserve(Children.size());
			for (auto& Result : Children)
			{
				auto& Child = static_cast<FVulkanRenderPassChild&>(*Result);
				Child.RecordedAccess.CommitOwnership(Family);
				Child.RecordedAccess = {};
				if (Child.Commands) Handles.push_back(Child.Commands->GetHandle());
				if (Child.DescriptorPools)
				{
					Payload.DescriptorPoolSetContainers.push_back(Child.DescriptorPools);
					Child.DescriptorPools = nullptr;
				}
				for (const auto& Allocation : Child.Allocations) Payload.RetainAllocation(Allocation);
				Payload.RetainAllocation(std::shared_ptr<IRHIPlatformRenderPassChild>(std::move(Result)));
			}
		}
		catch (...)
		{
			RHIEndRenderPass();
			throw;
		}
		if (!Handles.empty()) Primary->GetHandle().executeCommands(Handles);
		RHIEndRenderPass();
		if (!Handles.empty())
		{
			// vkCmdExecuteCommands makes the primary's recorded bindings undefined.
			Primary->InvalidateCachedState();
			RestoreCommandBufferState(*Primary, Payload);
		}
	}

	auto FVulkanCommandListContext::RHIEndRenderPass() -> void
	{
		CheckRecordingThread();
		Device.GetRenderPassManager().EndRenderPass(*this);
	}

	auto FVulkanCommandListContext::RHICopyBuffer(FRHIBuffer* SourceRHI, FRHIBuffer* DestinationRHI,
		std::span<const FRHIBufferCopyRegion> Regions) -> void
	{
		CheckRecordingThread();
#if DO_CHECK
		if (!HasValidationContext())
		{
			const auto ValidationResult = ValidateBufferCopies(SourceRHI, DestinationRHI, Regions);
			checkf(ValidationResult,
				"Invalid Vulkan buffer copy replay: {}", ToString(ValidationResult.error()));
		}
#endif
		auto* Source = FVulkanBuffer::Cast(SourceRHI);
		auto* Destination = FVulkanBuffer::Cast(DestinationRHI);
		RetainWriteRange(Source->GetWriteRange());
		RetainWriteRange(Destination->GetWriteRange());
		std::vector<vk::BufferCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			UseBufferRange(Source, Region.SourceOffset, Region.Size);
			UseBufferRange(Destination, Region.DestinationOffset, Region.Size);
			NativeRegions.emplace_back(uint64(Source->GetBackingOffset()) + Region.SourceOffset,
				uint64(Destination->GetBackingOffset()) + Region.DestinationOffset, Region.Size);
		}
		auto* CommandBuffer = GetCommandBuffer();
		CommandBuffer->BeginDiagnosticRegion("Durin.Transfer.BufferCopy");
		CommandBuffer->GetHandle().copyBuffer(
			Source->GetHandle(), Destination->GetHandle(), NativeRegions);
		CommandBuffer->EndDiagnosticRegion();
	}

	auto FVulkanCommandListContext::RHICopyBufferToTexture(FRHIBuffer* SourceRHI, FRHITexture* DestinationRHI,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		CheckRHIExecutionThread();
#if DO_CHECK
		if (!HasValidationContext())
		{
			const auto ValidationResult = ValidateBufferToTextureCopies(SourceRHI, DestinationRHI, Regions);
			checkf(ValidationResult,
				"Invalid Vulkan buffer-to-texture replay: {}", ToString(ValidationResult.error()));
		}
#endif
		auto* Source = FVulkanBuffer::Cast(SourceRHI);
		auto* Destination = static_cast<FVulkanTexture*>(DestinationRHI);
		RetainWriteRange(Source->GetWriteRange());
		std::vector<vk::BufferImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			const auto Footprint = GetBufferTextureCopyFootprint(*Destination, Region);
			requiref(Footprint, "Invalid Vulkan copy footprint: {}", ToString(Footprint.error()));
			UseBufferRange(Source, Region.BufferOffset, *Footprint);
			const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
				Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
			UseTextureRange(Destination, Range);
			NativeRegions.emplace_back(
				uint64(Source->GetBackingOffset()) + Region.BufferOffset, Region.BufferRowLength, Region.BufferImageHeight,
				vk::ImageSubresourceLayers(ToVulkanAspectFlags(Region.TextureAspect),
					Region.TextureMip, Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers),
				vk::Offset3D(Region.TextureOffset.X, Region.TextureOffset.Y, Region.TextureOffset.Z),
				vk::Extent3D(Region.TextureExtent.Width, Region.TextureExtent.Height, Region.TextureExtent.Depth));
		}
		auto* CommandBuffer = GetCommandBuffer();
		CommandBuffer->BeginDiagnosticRegion("Durin.Transfer.BufferToTexture");
		CommandBuffer->GetHandle().copyBufferToImage(Source->GetHandle(), Destination->Image,
			vk::ImageLayout::eTransferDstOptimal, NativeRegions);
		CommandBuffer->EndDiagnosticRegion();
	}

	auto FVulkanCommandListContext::RHICopyTextureToBuffer(FRHITexture* SourceRHI, FRHIBuffer* DestinationRHI,
		std::span<const FRHIBufferTextureCopyRegion> Regions) -> void
	{
		CheckRHIExecutionThread();
#if DO_CHECK
		if (!HasValidationContext())
		{
			const auto ValidationResult = ValidateTextureToBufferCopies(SourceRHI, DestinationRHI, Regions);
			checkf(ValidationResult,
				"Invalid Vulkan texture-to-buffer replay: {}", ToString(ValidationResult.error()));
		}
#endif
		auto* Source = static_cast<FVulkanTexture*>(SourceRHI);
		auto* Destination = FVulkanBuffer::Cast(DestinationRHI);
		RetainWriteRange(Destination->GetWriteRange());
		std::vector<vk::BufferImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			const auto Footprint = GetBufferTextureCopyFootprint(*Source, Region);
			requiref(Footprint, "Invalid Vulkan copy footprint: {}", ToString(Footprint.error()));
			const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
				Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
			UseTextureRange(Source, Range);
			UseBufferRange(Destination, Region.BufferOffset, *Footprint);
			NativeRegions.emplace_back(
				uint64(Destination->GetBackingOffset()) + Region.BufferOffset, Region.BufferRowLength, Region.BufferImageHeight,
				vk::ImageSubresourceLayers(ToVulkanAspectFlags(Region.TextureAspect),
					Region.TextureMip, Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers),
				vk::Offset3D(Region.TextureOffset.X, Region.TextureOffset.Y, Region.TextureOffset.Z),
				vk::Extent3D(Region.TextureExtent.Width, Region.TextureExtent.Height, Region.TextureExtent.Depth));
		}
		auto* CommandBuffer = GetCommandBuffer();
		CommandBuffer->BeginDiagnosticRegion("Durin.Readback.TextureToBuffer");
		CommandBuffer->GetHandle().copyImageToBuffer(Source->Image,
			vk::ImageLayout::eTransferSrcOptimal, Destination->GetHandle(), NativeRegions);
		CommandBuffer->EndDiagnosticRegion();
	}

	auto FVulkanCommandListContext::RHICopyTexture(FRHITexture* SourceRHI, FRHITexture* DestinationRHI,
		std::span<const FRHITextureCopyRegion> Regions) -> void
	{
		CheckRHIExecutionThread();
#if DO_CHECK
		if (!HasValidationContext())
		{
			const auto ValidationResult = ValidateTextureCopies(SourceRHI, DestinationRHI, Regions);
			checkf(ValidationResult,
				"Invalid Vulkan texture copy replay: {}", ToString(ValidationResult.error()));
		}
#endif
		auto* Source = static_cast<FVulkanTexture*>(SourceRHI);
		auto* Destination = static_cast<FVulkanTexture*>(DestinationRHI);
		std::vector<vk::ImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			const FRHITextureSubresourceRange SourceRange{Region.SourceAspect, Region.SourceMip, 1,
				Region.SourceFirstArrayLayer, Region.NumArrayLayers};
			const FRHITextureSubresourceRange DestinationRange{Region.DestinationAspect,
				Region.DestinationMip, 1, Region.DestinationFirstArrayLayer, Region.NumArrayLayers};
			UseTextureRange(Source, SourceRange);
			UseTextureRange(Destination, DestinationRange);
			NativeRegions.emplace_back(
				vk::ImageSubresourceLayers(ToVulkanAspectFlags(Region.SourceAspect),
					Region.SourceMip, Region.SourceFirstArrayLayer, Region.NumArrayLayers),
				vk::Offset3D(Region.SourceOffset.X, Region.SourceOffset.Y, Region.SourceOffset.Z),
				vk::ImageSubresourceLayers(ToVulkanAspectFlags(Region.DestinationAspect),
					Region.DestinationMip, Region.DestinationFirstArrayLayer, Region.NumArrayLayers),
				vk::Offset3D(Region.DestinationOffset.X, Region.DestinationOffset.Y, Region.DestinationOffset.Z),
				vk::Extent3D(Region.Extent.Width, Region.Extent.Height, Region.Extent.Depth));
		}
		auto* CommandBuffer = GetCommandBuffer();
		CommandBuffer->BeginDiagnosticRegion("Durin.Transfer.TextureCopy");
		CommandBuffer->GetHandle().copyImage(Source->Image, vk::ImageLayout::eTransferSrcOptimal,
			Destination->Image, vk::ImageLayout::eTransferDstOptimal, NativeRegions);
		CommandBuffer->EndDiagnosticRegion();
	}

#ifdef __APPLE__
	auto FVulkanCommandListContext::RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		// MoltenVK obtains the Metal drawable while encoding the window render
		// pass at native submission. Submit offscreen work first so drawable
		// availability cannot delay that work or its GPU completion signals.
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Presentation.SubmitBeforeViewport");
		return RHIFinalizePendingCommands();
	}
#endif
	auto FVulkanCommandListContext::RHIBeginDrawingViewport(FRHIViewport* Viewport, FRHITexture* RenderTargetRHI) -> void
	{
		CheckRHIExecutionThread();
		auto* VulkanViewport = static_cast<FVulkanViewport*>(Viewport);
		VulkanViewport->BeginDrawing();
	}

	auto FVulkanCommandListContext::RHIFinalizeForPresent(FRHIViewport* Viewport) -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRHIExecutionThread();
		if (!static_cast<FVulkanViewport*>(Viewport)->PreparePresent(*this)) return {};
		return RHIFinalizePendingCommands();
	}

	auto FVulkanCommandListContext::RHIEndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool bLockToVsync) -> void
	{
		CheckRHIExecutionThread();
		if (!bPresent)
		{
			return;
		}

		auto* VulkanViewport = static_cast<FVulkanViewport*>(Viewport);

		FVulkanQueue* PresentQueue = Device.GetPresentQueue();
		Device.DrainSubmissions();
		VulkanViewport->Present(*PresentQueue);
	}

	auto FVulkanCommandListContext::RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& GraphicsPipelineState) -> void
	{
		CheckRecordingThread();
		const auto* Previous = PendingGfxState->GetPipelineState();
		if (!Previous || Previous->GetKey().PipelineLayout != static_cast<FVulkanGraphicsPipelineState&>(GraphicsPipelineState).GetKey().PipelineLayout)
			GraphicsPushConstants.clear();
		PendingGfxState->SetGraphicsPipelineState(static_cast<FVulkanGraphicsPipelineState&>(GraphicsPipelineState), *GetCommandBuffer());
	}

	auto FVulkanCommandListContext::RHISetComputePipelineState(
		FRHIComputePipelineState& ComputePipelineState) -> void
	{
		CheckRHIExecutionThread();
		const auto* Previous = PendingComputeState->GetPipelineState();
		if (!Previous || Previous->GetKey().PipelineLayout != static_cast<FVulkanComputePipelineState&>(ComputePipelineState).GetKey().PipelineLayout)
			ComputePushConstants.clear();
		PendingComputeState->SetComputePipelineState(
			static_cast<FVulkanComputePipelineState&>(ComputePipelineState),
			*GetCommandBuffer());
	}

	auto FVulkanCommandListContext::RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* InVertexBuffer, uint32 Offset) -> void
	{
		CheckRecordingThread();
		if (!InVertexBuffer)
		{
			BoundVertexBuffers.erase(StreamIndex);
			return;
		}
		checkf(EnumHasAnyFlags(InVertexBuffer->GetUsage(), EBufferUsageFlags::VertexBuffer),
			"Bound vertex buffer requires VertexBuffer usage.");
		checkf(Offset <= InVertexBuffer->GetSize(),
			"Bound vertex buffer offset exceeds the resource.");
		auto* VertexBuffer = FVulkanBuffer::Cast(InVertexBuffer);
		require(Offset <= VertexBuffer->GetMappedSize());
		BoundVertexBuffers[StreamIndex] = {VertexBuffer->GetBackingBuffer(), Offset, VertexBuffer->GetWriteRange(), InVertexBuffer};
		RetainWriteRange(VertexBuffer->GetWriteRange());
		vk::Buffer BufferHandle = VertexBuffer->GetHandle();
		GetCommandBuffer()->BindVertexBuffer(StreamIndex, BufferHandle, uint64(Offset) + VertexBuffer->GetBackingOffset());
	}

	static constexpr auto DeduceIndexType(uint32 Stride) -> vk::IndexType
	{
		if (Stride == 2) { return vk::IndexType::eUint16; }
		if (Stride == 4) { return vk::IndexType::eUint32; }
		checkf(false, "Unsupported index buffer stride: {}", Stride);
		return vk::IndexType::eUint16;
	}

	auto FVulkanCommandListContext::RHIBindIndexBuffer(FRHIBuffer* InIndexBuffer, uint32 Offset) -> void
	{
		CheckRecordingThread();
		if (!InIndexBuffer)
		{
			BoundIndexBuffer = nullptr;
			BoundIndexWriteRange.reset();
			BoundLogicalIndexBuffer = nullptr;
			BoundIndexBufferOffset = 0;
			return;
		}
		checkf(EnumHasAnyFlags(InIndexBuffer->GetUsage(), EBufferUsageFlags::IndexBuffer),
			"Bound index buffer requires IndexBuffer usage.");
		checkf((InIndexBuffer->GetStride() == 2 || InIndexBuffer->GetStride() == 4)
			&& Offset <= InIndexBuffer->GetSize()
			&& (Offset % InIndexBuffer->GetStride()) == 0,
			"Bound index buffer requires an aligned uint16 or uint32 format.");
		auto* IndexBuffer = FVulkanBuffer::Cast(InIndexBuffer);
		require(Offset <= IndexBuffer->GetMappedSize());
		BoundLogicalIndexBuffer = InIndexBuffer;
		BoundIndexBuffer = IndexBuffer->GetBackingBuffer();
		BoundIndexWriteRange = IndexBuffer->GetWriteRange();
		RetainWriteRange(BoundIndexWriteRange);
		BoundIndexBufferOffset = Offset;
		GetCommandBuffer()->BindIndexBuffer(IndexBuffer->GetHandle(), uint64(Offset) + IndexBuffer->GetBackingOffset(),
			DeduceIndexType(IndexBuffer->GetStride()));
	}

	void FVulkanCommandListContext::UseBufferRange(FVulkanBuffer* Buffer, uint64 Offset, uint64 Size)
	{
		require(Size && Offset <= Buffer->GetSize() && Size <= Buffer->GetSize() - Offset);
		if (!Buffer->IsUniformPage())
		{
			auto& Owner = Buffer->GetStateTracker();
			if (bIndependentPrimary || Inheritance)
				RecordedAccess.Buffers.push_back(&Owner);
			else
				require(Owner.Claim(Queue->GetFamilyIndex()));
		}
	}

	void FVulkanCommandListContext::UseTextureRange(FVulkanTexture* Texture, FRHITextureSubresourceRange Range)
	{
		auto& Owner = Texture->GetStateTracker();
		if (bIndependentPrimary || Inheritance)
			RecordedAccess.Images.push_back({&Owner, Range});
		else
			require(Owner.ClaimOwnership(Range, Queue->GetFamilyIndex()));
	}

	void FVulkanCommandListContext::RecordBarriers(const FVulkanTransitionBatch& Batch)
	{
		CheckRecordingThread();
		require(!Inheritance);
		if (bIndependentPrimary)
		{
			require(Queue == Device.GetGraphicsQueue() && GetPipeline() == ERHIPipeline::Graphics);
			// Capture the same owners as ordinary uses before a later rename can redirect a handle.
			for (const auto& Entry : Batch.Infos)
			{
				if (Entry.Buffer) UseBufferRange(FVulkanBuffer::Cast(Entry.Buffer), 0, Entry.Buffer->GetSize());
				else UseTextureRange(static_cast<FVulkanTexture*>(Entry.Texture), Entry.Range);
			}
		}
		else
		{
			const auto Valid = Batch.ValidateOwnership(Queue->GetFamilyIndex());
			requiref(Valid, "{}", Valid.error());
		}
		for (const auto& Entry : Batch.Infos)
			if (Entry.Buffer) RetainWriteRange(FVulkanBuffer::Cast(Entry.Buffer)->GetWriteRange());
		auto Commands = GetCommandBuffer()->GetHandle();
		const auto* Capabilities = RHI->RHIGetCapabilities();
		check(Capabilities);
		// A full split fallback keeps buffer then image order, but both
		// batches must be valid before either can reach the command buffer.
		if (Capabilities->bSupportsSynchronization2)
		{
			const auto Barriers = BuildBarrierSet(Batch);
			if (!Barriers.Buffers.empty())
				Commands.pipelineBarrier2(vk::DependencyInfo().setBufferMemoryBarriers(Barriers.Buffers));
			if (!Barriers.Images.empty())
				Commands.pipelineBarrier2(vk::DependencyInfo().setImageMemoryBarriers(Barriers.Images));
		}
		else
		{
			FVulkanLegacyStages BufferStages, ImageStages;
			std::vector<vk::BufferMemoryBarrier> Buffers;
			std::vector<vk::ImageMemoryBarrier> Images;
			Buffers.reserve(Batch.Infos.size());
			Images.reserve(Batch.Infos.size());
			PrepareBufferBarriers(Batch.Infos,
				[&](const FVulkanBufferBarrier& Input) { Buffers.push_back(Input.EncodeLegacy(BufferStages)); });
			PrepareImageBarriers(Batch.Infos,
				[&](const FVulkanImageBarrier& Input) { Images.push_back(Input.EncodeLegacy(ImageStages)); });
			if (!Buffers.empty())
				Commands.pipelineBarrier(BufferStages.Source, BufferStages.Destination, {}, {}, Buffers, {});
			if (!Images.empty())
				Commands.pipelineBarrier(ImageStages.Source, ImageStages.Destination, {}, {}, {}, Images);
		}
		if (bIndependentPrimary) return;
		Batch.CommitBarrier(Queue->GetFamilyIndex());
	}

	void FVulkanCommandListContext::RHITransition(std::span<const FRHITransitionInfo> Infos)
	{
		RecordBarriers({Infos});
	}

	auto FVulkanCommandListContext::RHIAliasingBarrier(const FRHITransientAliasingBarrier& Handoff) -> void
	{
		CheckRHIExecutionThread();
		// A pooled handle must not resolve Tracked against its previous occupant.
		for (auto* Resource : {Handoff.Before, Handoff.After})
		{
			if (!Resource) continue;
			require(Resource->GetResourceType() == ERHIResourceType::Texture || Resource->GetResourceType() == ERHIResourceType::Buffer);
			PublishTrackedAccess({static_cast<FRHIViewableResource*>(Resource), ERHIAccess::None, ERHIPipeline::None});
		}
		if (!Handoff.After) return; // No memory dependency until the next acquisition.
		const vk::MemoryBarrier Barrier(vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
			vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
		GetCommandBuffer()->GetHandle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
			vk::PipelineStageFlagBits::eAllCommands, {}, Barrier, {}, {});
	}

	auto FVulkanCommandListContext::CanBatchTransitions() const -> bool
	{
		return bInsideGPUSubmission && Device.BatchTransitions();
	}

	void FVulkanCommandListContext::RecordHandoff(
		const std::shared_ptr<FVulkanTransition>& Transition, bool Release)
	{
		// An already covered wait can also occur after ordinary commands.
		// Keep that acquire in Execute so it cannot reopen the prefix.
		const bool Batch = CanBatchTransitions();
		auto Phase = EPhase::Execute;
		if (Batch && Release) Phase = EPhase::Release;
		else if (Batch && CurrentPhase <= EPhase::Acquire) Phase = EPhase::Acquire;
		auto& Payload = GetPayload(Phase);
		auto* Commands = GetPrimaryCommandBuffer(Payload);
		Transition->RecordHandoff(Commands->GetHandle(), Release, Payload.GetSyncPoint());
		Payload.Owners.insert(Transition);
		if (Release)
		{
			if (!Batch) GetPayload(EPhase::Signal);
			Transition->ExecutionSignal = Payload.GetSyncPoint();
		}
	}

	auto FVulkanCommandListContext::RHIBeginTransition(
		const std::shared_ptr<FRHITransition>& Transition) -> void
	{
		CheckRHIExecutionThread();
		auto VulkanTransition = std::dynamic_pointer_cast<FVulkanTransition>(Transition);
		requiref(VulkanTransition && &VulkanTransition->Device == &Device,
			"Vulkan split transition has an incompatible backend object.");
		if (VulkanTransition->Handoff) VulkanTransition->PrepareHandoff();
		if (GetPipeline() == Transition->GetSignalPipeline())
		{
			if (VulkanTransition->Handoff) RecordHandoff(VulkanTransition, true);
			else VulkanTransition->ExecutionSignal = GetPayload(EPhase::Signal).GetSyncPoint();
			return;
		}
		if (VulkanTransition->Handoff || Transition->GetInfos().empty()) return;
		requiref(VulkanTransition->BeginOn(Queue->GetId()),
			"Vulkan split transition begin is not single-use.");
		if (!Device.GetQueueCapabilities().bSplitBarriers) return;
		const FVulkanTransitionBatch Batch{Transition->GetResolvedInfos()};
		const auto Valid = Batch.ValidateOwnership(Queue->GetFamilyIndex());
		requiref(Valid, "{}", Valid.error());
		// Renames replace the entire allocation. Keep event pairs on stable backings.
		if (std::ranges::any_of(Batch.Infos, [](const auto& Entry) {
			return Entry.Buffer && EnumHasAnyFlags(Entry.Buffer->GetUsage(), EBufferUsageFlags::CPUWriteDiscard);
		})) return;
		auto Barriers = BuildBarrierSet(Batch);
		const auto EmptyBarrier = vk::MemoryBarrier2().setSrcStageMask(vk::PipelineStageFlagBits2::eAllCommands)
			.setDstStageMask(vk::PipelineStageFlagBits2::eAllCommands);
		const bool bEmpty = Barriers.Buffers.empty() && Barriers.Images.empty();
		const vk::DependencyInfo Dependency = vk::DependencyInfo()
			.setMemoryBarrierCount(bEmpty ? 1u : 0u).setPMemoryBarriers(bEmpty ? &EmptyBarrier : nullptr)
			.setBufferMemoryBarriers(Barriers.Buffers)
			.setImageMemoryBarriers(Barriers.Images);
		GetCommandBuffer()->GetHandle().setEvent2(
			VulkanTransition->GetOrCreateEvent(), Dependency);
	}

	auto FVulkanCommandListContext::RHIEndTransition(
		const std::shared_ptr<FRHITransition>& Transition) -> void
	{
		CheckRHIExecutionThread();
		auto VulkanTransition = std::dynamic_pointer_cast<FVulkanTransition>(Transition);
		requiref(VulkanTransition && &VulkanTransition->Device == &Device,
			"Vulkan split transition has an incompatible backend object.");
		if (GetPipeline() == Transition->GetWaitPipeline())
		{
			AddTransitionWait(*VulkanTransition);
			VulkanTransition->ExecutionSignal = {};
			if (VulkanTransition->Handoff) RecordHandoff(VulkanTransition, false);
		}
		if (VulkanTransition->Handoff) return;
		if (Transition->GetInfos().empty())
		{
			if (HasRHIPipeline(Transition->GetSrcPipelines(), GetPipeline()))
				GetCommandBuffer()->GetHandle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
					vk::PipelineStageFlagBits::eAllCommands, {}, {}, {}, {});
			return;
		}
		requiref(VulkanTransition->EndOn(Queue->GetId()),
			"Vulkan split transition must end on the physical queue where it began.");
		const FVulkanTransitionBatch Batch{Transition->GetResolvedInfos()};
		if (!VulkanTransition->GetEvent()) return RecordBarriers(Batch);
		const auto Valid = Batch.ValidateOwnership(Queue->GetFamilyIndex());
		requiref(Valid, "{}", Valid.error());
		auto Barriers = BuildBarrierSet(Batch);
		const std::array Events{VulkanTransition->GetEvent()};
		const auto EmptyBarrier = vk::MemoryBarrier2().setSrcStageMask(vk::PipelineStageFlagBits2::eAllCommands)
			.setDstStageMask(vk::PipelineStageFlagBits2::eAllCommands);
		const bool bEmpty = Barriers.Buffers.empty() && Barriers.Images.empty();
		const std::array Dependencies{vk::DependencyInfo()
			.setMemoryBarrierCount(bEmpty ? 1u : 0u).setPMemoryBarriers(bEmpty ? &EmptyBarrier : nullptr)
			.setBufferMemoryBarriers(Barriers.Buffers)
			.setImageMemoryBarriers(Barriers.Images)};
		GetCommandBuffer()->GetHandle().waitEvents2(Events, Dependencies);
		Batch.CommitBarrier(Queue->GetFamilyIndex());
	}

	auto FVulkanCommandListContext::RHIWriteBuffer(
		FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void
	{
		CheckRHIExecutionThread();
		check(Buffer);
		FVulkanBuffer::Cast(Buffer)->Write(*this, Offset, Data);
	}

	auto FVulkanCommandListContext::RHIInitializeTexture(
		FRHITexture* Texture) -> void
	{
		CheckRHIExecutionThread();
		RHI->InitializeTexture(*this, Texture);
	}

	auto FVulkanCommandListContext::RHIUpdateTexture2D(
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		const FUpdateTextureRegion2D& UpdateRegion,
		uint32 SourcePitch,
		FByteView SourceData) -> void
	{
		CheckRHIExecutionThread();
		RHI->UpdateTexture2D(
			*this, Texture, MipIndex, ArraySlice,
			UpdateRegion, SourcePitch, SourceData);
	}

	auto FVulkanCommandListContext::RHIUpdateTexture3D(
		FRHITexture* Texture,
		uint32 MipIndex,
		const FUpdateTextureRegion3D& UpdateRegion,
		uint32 SourceRowPitch,
		uint32 SourceDepthPitch,
		FByteView SourceData) -> void
	{
		CheckRHIExecutionThread();
		RHI->UpdateTexture3D(*this, Texture, MipIndex, UpdateRegion,
			SourceRowPitch, SourceDepthPitch, SourceData);
	}

	auto FVulkanCommandListContext::RHIReadTexture2D(
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		FByteBuffer& OutData) -> bool
	{
		CheckRHIExecutionThread();
		return RHI->ReadTexture2D(
			*this, Texture, MipIndex, ArraySlice, OutData);
	}

	auto FVulkanCommandListContext::RHIEnqueueTextureReadback(FRHITexture* Texture,
		uint32 MipIndex, uint32 ArraySlice, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		CheckRHIExecutionThread();
		if (Request->GetState() != ERHITextureReadbackState::Pending) { Request->Abandon(); return; }
		RHIPollReadbacks();
		if (Request->IsSnapshot())
		{
			// Only private immutable copies may be deferred. Ordinary reads must
			// observe the texture at this point in the command stream.
			if (Snapshots.size() >= 64) return Request->Fail();
			Snapshots.push_back({FTextureRHIRef(Texture), std::move(Request)});
			SubmitSnapshots();
			return;
		}
		FByteBuffer Unused;
		if (PendingReadbacks.size() >= 8
			|| !RHI->ReadTexture2D(*this, Texture, MipIndex, ArraySlice, Unused, Request)) Request->Fail();
	}

	auto FVulkanCommandListContext::RHIEnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 NumBytes, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		CheckRHIExecutionThread();
		if (!Request) return;
		if (Request->GetState() != ERHIGPUReadbackState::Pending) { Request->Abandon(); return; }
		RHIPollReadbacks();
		if (PendingReadbacks.size() >= 8 || !Source || !NumBytes || Offset > Source->GetSize() || NumBytes > Source->GetSize() - Offset) { Request->Fail(); return; }
		auto Range = TryAcquireReadbackRange(NumBytes, std::max<uint64>(16, Device.GetGpuProperties().limits.nonCoherentAtomSize));
		if (!Range) { Request->Fail(); return; }
		GVulkanMemoryBaselineTracker.RecordReadback(NumBytes);
		const std::array Before{FRHITransitionInfo{Range.GetBuffer(), ERHIAccess::Discard, ERHIAccess::TransferWrite}};
		GetHighestLevelContext().RHITransition(Before);
		const std::array Regions{FRHIBufferCopyRegion{Offset, Range.GetOffset(), NumBytes}};
		GetHighestLevelContext().RHICopyBuffer(Source, Range.GetBuffer(), Regions);
		const std::array After{FRHITransitionInfo{Range.GetBuffer(), ERHIAccess::TransferWrite, ERHIAccess::HostRead}};
		GetHighestLevelContext().RHITransition(After);
		SubmitReadback(std::move(Range), std::move(Request));
	}

	void FVulkanCommandListContext::SubmitSnapshots()
	{
		while (!Snapshots.empty() && PendingReadbacks.size() < 8)
		{
			auto& Next = Snapshots.front();
			FByteBuffer Unused;
			if (!RHI->ReadTexture2D(*this, Next.Texture, 0, 0, Unused, Next.Request))
			{
				if (!PendingReadbacks.empty()) break;
				Next.Request->Fail();
			}
			Snapshots.pop_front();
		}
	}

	auto FVulkanCommandListContext::TryAcquireReadbackRange(uint64 Size, uint64 Alignment, bool bSnapshot)
		-> FVulkanTransferRange
	{
		CheckRHIExecutionThread();
		constexpr uint64 MaximumReadbackBytes = 64ull * 1024 * 1024;
		uint64 LiveBytes = 0;
		for (const auto& Readback : PendingReadbacks) LiveBytes += Readback.Range.GetSize();
		// An oversized snapshot gets one exclusive dedicated range (up to 8K RGBA32F).
		if (LiveBytes >= MaximumReadbackBytes || Size > MaximumReadbackBytes - LiveBytes)
		{
			if (!bSnapshot || LiveBytes || Size > 512ull * 1024 * 1024) return {};
		}
		auto& Payload = GetPayload();
		auto Result = Device.GetReadbackArena().Acquire(Size, Alignment, Payload.GetSyncPoint());
		if (Result.Range)
		{
			Payload.bRequiresSignal = true;
			Payload.RetainAllocation(Result.Range.GetAllocationOwner());
		}
		return std::move(Result.Range);
	}

	auto FVulkanCommandListContext::SubmitReadback(FVulkanTransferRange Range,
		std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Readback.SubmitCopy");
		// Seal at the copy so later updates cannot change the result. The range
		// pins the exact pending point until polling observes GPU retirement.
		Device.GetSubmissionCoordinator().SubmitPendingContexts(this,
			FVulkanSubmissionCoordinator::EAcceptance::ReplayBoundary);
		PendingReadbacks.push_back({std::move(Range), std::move(Request)});
	}

	auto FVulkanCommandListContext::RHIPollReadbacks() -> void
	{
		CheckRHIExecutionThread();
		if (PendingReadbacks.empty()) return;
		Device.PollQueues();
		std::erase_if(PendingReadbacks, [](FPendingReadback& Readback) {
			const auto State = Readback.Range.GetSyncPoint().GetState();
			// Canceled in-flight copies still count against admission and byte limits.
			if (State == ERHIGPUSubmissionState::Pending || State == ERHIGPUSubmissionState::Submitted) return false;
			if (Readback.Request->GetState() == ERHITextureReadbackState::Canceled)
			{
				// Publication cancellation still waits for native completion before reuse.
				Readback.Request->Fail();
				Readback.Range.Retire();
				return true;
			}
			if (State == ERHIGPUSubmissionState::Complete)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Readback.Publish");
				Readback.Range.Invalidate();
				const auto* Data = Readback.Range.GetMappedPointer();
				if (Data) Readback.Request->Complete(FByteBuffer(Data, Data + Readback.Range.GetSize()));
				else Readback.Request->Fail();
			}
			else Readback.Request->Fail();
			Readback.Range.Retire();
			return true;
		});
		Device.GetReadbackArena().ReclaimCompleted();
		SubmitSnapshots();
	}

	auto FVulkanCommandListContext::RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void
	{
		CheckRHIExecutionThread();
		const auto Match = std::ranges::find_if(PendingReadbacks,
			[&Request](const auto& Readback) { return Readback.Request.get() == &Request; });
		if (Match == PendingReadbacks.end())
		{
			if (this == Device.GetImmediateContext() && Device.GetComputeQueue())
				Device.GetQueueContext(Device.GetComputeQueue()->GetId())->RHIWaitForBufferReadback(Request);
			return;
		}
		const auto SyncPoint = Match->Range.GetSyncPoint();
		if (auto* Queue = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue))
			Queue->WaitForSyncPoint(SyncPoint, UINT64_MAX);
		RHIPollReadbacks();
	}


	auto FVulkanCommandListContext::RHIBlockUntilGPUIdle() -> void
	{
		CheckRHIExecutionThread();
		Device.GetSubmissionCoordinator().SubmitPendingContexts(this);
		Device.WaitUtilIdle();
	}

	auto FVulkanCommandListContext::RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void
	{
		CheckRecordingThread();
		require(Data && Size && Offset % 4 == 0 && Size % 4 == 0
			&& uint64(Offset) + Size <= Device.GetGpuProperties().limits.maxPushConstantsSize);
		auto& Words = StageFlags == EShaderStageFlags::Compute ? ComputePushConstants : GraphicsPushConstants;
		// One latest value per stage mask and aligned word bounds retained state even
		// when callers repeatedly overwrite overlapping constant ranges.
		for (uint32 Byte = 0; Byte < Size; Byte += 4)
		{
			std::erase_if(Words, [&](const auto& Word) {
				return Word.Stages == StageFlags && Word.Offset == Offset + Byte;
			});
			auto& Word = Words.emplace_back(StageFlags, Offset + Byte);
			std::memcpy(Word.Data.data(), static_cast<const std::byte*>(Data) + Byte, 4);
		}
		if (StageFlags == EShaderStageFlags::Compute)
		{
			PendingComputeState->PushConstants(*this, StageFlags, Offset, Size, Data);
			return;
		}
		FVulkanGraphicsPipelineState* PipelineState = PendingGfxState->GetPipelineState();
		check(PipelineState);
		PipelineState->PushConstants(*this, StageFlags, Offset, Size, Data);
	}

	auto FVulkanCommandListContext::RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void
	{
		CheckRecordingThread();
		const bool bCompute = InShader && InShader->GetFrequency() == EShaderFrequency::Compute;
#if DO_CHECK
		if (!HasValidationContext())
		{
			check(InShader);
			check(bCompute ? PendingComputeState->GetPipelineState() != nullptr : PendingGfxState->GetPipelineState() != nullptr);
			const auto& Layout = bCompute ? PendingComputeState->GetPipelineState()->GetKey().PipelineLayout
				: PendingGfxState->GetPipelineState()->GetKey().PipelineLayout;
			const auto Stage = bCompute ? EShaderStageFlags::Compute
				: InShader->GetFrequency() == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;
			const auto Result = ValidateShaderParameterUpdate(*Layout, Stage, InResourceParameters);
			checkf(Result, "Invalid shader parameter update: {}", ToString(Result.error()));
		}
#endif
		if (bCompute)
			PendingComputeState->SetShaderParameters(InShader, InResourceParameters);
		else
			PendingGfxState->SetShaderParameters(InShader, InResourceParameters);
	}

	auto FVulkanCommandListContext::RHIDispatch(uint32 GroupCountX,
		uint32 GroupCountY, uint32 GroupCountZ) -> void
	{
		CheckRHIExecutionThread();
		check(PendingComputeState->GetPipelineState());
		const FRHICapabilities* Capabilities = RHI->RHIGetCapabilities();
		check(Capabilities);
		checkf(GroupCountX > 0 && GroupCountY > 0 && GroupCountZ > 0
			&& GroupCountX <= Capabilities->MaxComputeWorkGroupCount[0]
			&& GroupCountY <= Capabilities->MaxComputeWorkGroupCount[1]
			&& GroupCountZ <= Capabilities->MaxComputeWorkGroupCount[2],
			"Compute dispatch group counts are outside the published limits.");
		PendingComputeState->Dispatch(*this, GroupCountX, GroupCountY, GroupCountZ);
	}

	auto FVulkanCommandListContext::RHIDispatchIndirect(
		FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void
	{
		CheckRHIExecutionThread();
		check(PendingComputeState->GetPipelineState());
		auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		UseBufferRange(Buffer, Offset, sizeof(FRHIDispatchIndirectArguments));
		RetainWriteRange(Buffer->GetWriteRange());
		PendingComputeState->DispatchIndirect(*this, Buffer->GetHandle(), Buffer->GetBackingOffset() + Offset);
	}

	auto FVulkanCommandListContext::ValidateDrawBindings(uint32 VertexCount,
		uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance,
		bool bIndexed, bool bIndirect) -> void
	{
		const FVulkanGraphicsPipelineState* PipelineState =
			PendingGfxState->GetPipelineState();
		checkf(PipelineState, "Draw requires an active graphics pipeline.");
		std::unordered_set<uint32> ValidatedStreams;
		for (const FRHIVertexElementIdentity& Element :
			*PipelineState->GetKey().VertexElements)
		{
			if (!ValidatedStreams.insert(Element.StreamIndex).second) continue;
			const auto It = BoundVertexBuffers.find(Element.StreamIndex);
			checkf(It != BoundVertexBuffers.end() && It->second.Buffer,
				"Draw is missing required vertex stream {}.", Element.StreamIndex);
			FRHIBuffer* Buffer = It->second.Buffer;
			checkf(EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::VertexBuffer)
				&& (Buffer->GetStride() == 0 || Buffer->GetStride() == Element.Stride)
				&& (It->second.Offset % Element.Stride) == 0,
				"Draw vertex stream {} is incompatible with the declaration.",
				Element.StreamIndex);
			// GPU-selected indices have no exact CPU range. Check ownership of the
			// reachable suffix without asserting logical access for unused bytes.
			const bool PerInstance = Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance;
			auto* VulkanBuffer = FVulkanBuffer::Cast(Buffer);
			if (bIndirect || (bIndexed && !PerInstance))
			{
				checkf(Element.Stride <= Buffer->GetSize() - It->second.Offset,
					"Draw vertex stream {} has no complete element.", Element.StreamIndex);
				UseBufferRange(VulkanBuffer, It->second.Offset, Buffer->GetSize() - It->second.Offset);
				continue;
			}
			const uint64 ElementCount = PerInstance ? InstanceCount : VertexCount;
			const uint64 FirstElement = PerInstance ? FirstInstance : FirstVertex;
			const uint64 RequiredElements = FirstElement + ElementCount;
			checkf(RequiredElements <= (Buffer->GetSize() - It->second.Offset)
				/ Element.Stride,
				"Draw vertex stream {} range exceeds the bound buffer.",
				Element.StreamIndex);
			const uint64 ValidationOffset = It->second.Offset
				+ FirstElement * Element.Stride;
			const uint64 ValidationSize = ElementCount * Element.Stride;
			checkf(VulkanBuffer->GetSize() >= ValidationOffset
				&& ValidationSize <= VulkanBuffer->GetSize() - ValidationOffset,
				"Draw vertex stream exceeds the buffer size.");
			UseBufferRange(VulkanBuffer, ValidationOffset, ValidationSize);
		}
	}

	auto FVulkanCommandListContext::RHIDraw(const FRHIDrawArguments& Arguments) -> void
	{
		CheckRecordingThread();
		if (Arguments.VertexCount == 0 || Arguments.InstanceCount == 0) return;
		ValidateDrawBindings(Arguments.VertexCount, Arguments.InstanceCount,
			Arguments.FirstVertex, Arguments.FirstInstance, false);
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().draw(Arguments.VertexCount,
				Arguments.InstanceCount, Arguments.FirstVertex, Arguments.FirstInstance);
		}
	}

	auto FVulkanCommandListContext::RHIDrawIndexed(
		const FRHIDrawIndexedArguments& Arguments) -> void
	{
		CheckRecordingThread();
		if (Arguments.IndexCount == 0 || Arguments.InstanceCount == 0) return;
		checkf(BoundIndexBuffer, "Indexed draw requires a bound index buffer.");
		{
			const uint64 AvailableIndices =
				(BoundIndexBuffer->GetSize() - BoundIndexBufferOffset)
				/ BoundIndexBuffer->GetStride();
			checkf(static_cast<uint64>(Arguments.FirstIndex) + Arguments.IndexCount
				<= AvailableIndices, "Indexed draw range exceeds the bound index buffer.");
			auto* VulkanIndexBuffer =
				FVulkanBuffer::Cast(BoundIndexBuffer.GetReference());
			const uint64 IndexValidationOffset = BoundIndexBufferOffset
				+ static_cast<uint64>(Arguments.FirstIndex)
					* BoundIndexBuffer->GetStride();
			const uint64 IndexValidationSize =
				static_cast<uint64>(Arguments.IndexCount)
					* BoundIndexBuffer->GetStride();
			checkf(VulkanIndexBuffer->GetSize() >= IndexValidationOffset
				&& IndexValidationSize <= VulkanIndexBuffer->GetSize() - IndexValidationOffset,
				"Indexed draw exceeds the buffer size.");
			UseBufferRange(VulkanIndexBuffer, IndexValidationOffset, IndexValidationSize);
		}
		ValidateDrawBindings(Arguments.IndexCount, Arguments.InstanceCount, 0,
			Arguments.FirstInstance, true);
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().drawIndexed(Arguments.IndexCount,
				Arguments.InstanceCount, Arguments.FirstIndex, Arguments.VertexOffset,
				Arguments.FirstInstance);
		}
	}

	auto FVulkanCommandListContext::RHIDrawIndirect(
		FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void
	{
		CheckRecordingThread();
		checkf(PendingGfxState->GetPipelineState(),
			"Indirect draw requires an active graphics pipeline.");
		auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		ValidateDrawBindings(0, 0, 0, 0, false, true);
		UseBufferRange(Buffer, Offset, sizeof(FRHIDrawIndirectArguments));
		RetainWriteRange(Buffer->GetWriteRange());
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().drawIndirect(Buffer->GetHandle(), Buffer->GetBackingOffset() + Offset,
				1, sizeof(FRHIDrawIndirectArguments));
		}
	}

	auto FVulkanCommandListContext::RHIDrawIndexedIndirect(
		FRHIBuffer* ArgumentBuffer, uint64 Offset) -> void
	{
		CheckRecordingThread();
		checkf(PendingGfxState->GetPipelineState(),
			"Indexed indirect draw requires an active graphics pipeline.");
		checkf(BoundIndexBuffer,
			"Indexed indirect draw requires a bound index buffer.");
		auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		ValidateDrawBindings(0, 0, 0, 0, true, true);
		UseBufferRange(FVulkanBuffer::Cast(BoundIndexBuffer.GetReference()), BoundIndexBufferOffset,
			BoundIndexBuffer->GetSize() - BoundIndexBufferOffset);
		UseBufferRange(Buffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
		RetainWriteRange(Buffer->GetWriteRange());
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().drawIndexedIndirect(Buffer->GetHandle(),
				Buffer->GetBackingOffset() + Offset, 1, sizeof(FRHIDrawIndexedIndirectArguments));
		}
	}

	auto FVulkanCommandListContext::GetCommandBuffer() -> FVulkanCommandBuffer*
	{
		CheckRecordingThread();
		if (Inheritance)
		{
			if (!Secondary)
			{
				Pool = &Queue->AcquireCommandBufferPool(vk::CommandBufferLevel::eSecondary);
				Secondary = Pool->Create();
				Secondary->Begin(&*Inheritance);
			}
			return Secondary;
		}
		return GetPrimaryCommandBuffer(GetPayload());
	}

	auto FVulkanCommandListContext::GetPrimaryCommandBuffer(FVulkanPayload& Payload) -> FVulkanCommandBuffer*
	{
		if (Payload.CommandBuffers.empty())
		{
			PrepareNewCommandBuffer(Payload);
		}
		return Payload.CommandBuffers.back();
	}

	auto FVulkanCommandListContext::RHISetShaderUniformBuffer(FRHIShader* InShader, uint32 SetIndex, uint32 BindIndex, FRHIBuffer* InUniformBuffer) -> void
	{
		CheckRHIExecutionThread();
	}

	auto FVulkanCommandListContext::AddWaitSemaphore(vk::PipelineStageFlags InWaitFlag, FVulkanSemaphore* InWaitSemaphore) -> void
	{
		CheckRHIExecutionThread();
		AddWaitSemaphores(InWaitFlag, std::span(&InWaitSemaphore, 1));
	}

	auto FVulkanCommandListContext::AddWaitSemaphores(vk::PipelineStageFlags InWaitFlag, std::span<FVulkanSemaphore*> InWaitSemaphores) -> void
	{
		CheckRHIExecutionThread();
		if (InWaitSemaphores.empty()) return;
		auto& Payload = GetPayload(EPhase::Wait);
		Payload.WaitSemaphores.insert(Payload.WaitSemaphores.end(), InWaitSemaphores.begin(), InWaitSemaphores.end());
		Payload.WaitFlags.insert(Payload.WaitFlags.end(), InWaitSemaphores.size(), InWaitFlag);
	}

	auto FVulkanCommandListContext::AddSignalSemaphore(FVulkanSemaphore* InSignalSemaphore) -> void
	{
		CheckRHIExecutionThread();
 		AddSignalSemaphores(std::span(&InSignalSemaphore, 1));
	}

	auto FVulkanCommandListContext::AddSignalSemaphores(std::span<FVulkanSemaphore*> InSignalSemaphores) -> void
	{
		CheckRHIExecutionThread();
		if (InSignalSemaphores.empty()) return;
		auto& Payload = GetPayload(EPhase::Signal);
		Payload.SignalSemaphores.insert(Payload.SignalSemaphores.end(), InSignalSemaphores.begin(), InSignalSemaphores.end());
	}

	auto FVulkanCommandListContext::NotifyDeleted_Image(vk::Image Image) -> void
	{
		CheckRHIExecutionThread();
	}

	auto FVulkanCommandListContext::NotifyDeleted_GraphicsPipeline(
		FVulkanGraphicsPipelineState* PipelineState) -> void
	{
		CheckRHIExecutionThread();
		if (PendingGfxState->GetPipelineState() == PipelineState) GraphicsPushConstants.clear();
		PendingGfxState->NotifyDeletedPipeline(PipelineState);
	}

	auto FVulkanCommandListContext::NotifyDeleted_ComputePipeline(
		FVulkanComputePipelineState* PipelineState) -> void
	{
		CheckRHIExecutionThread();
		if (PendingComputeState->GetPipelineState() == PipelineState) ComputePushConstants.clear();
		PendingComputeState->NotifyDeletedPipeline(PipelineState);
	}

	auto FVulkanCommandListContext::RetainAllocation(const std::shared_ptr<void>& Owner) -> void
	{
		if (Inheritance) SecondaryAllocations.insert(Owner);
		else GetPayload().RetainAllocation(Owner);
	}

	auto FVulkanCommandListContext::RetainWriteRange(
		const std::shared_ptr<FRHIDynamicBufferWriteRange>& Range) -> void
	{
		if (!Range) return;
		Range->AddGPUUse(Inheritance ? ParentSignal : GetPayload().GetSyncPoint());
		RetainAllocation(Range);
	}

	auto FVulkanCommandListContext::RefreshBufferBindings(FRHIBuffer* LogicalBuffer) -> void
	{
		for (auto& [Stream, Binding] : BoundVertexBuffers)
			if (Binding.LogicalBuffer.GetReference() == LogicalBuffer)
				RHIBindVertexBuffer(Stream, LogicalBuffer, Binding.Offset);
		if (BoundLogicalIndexBuffer.GetReference() == LogicalBuffer)
			RHIBindIndexBuffer(LogicalBuffer, BoundIndexBufferOffset);
	}

	FVulkanDescriptorPoolSetContainer& FVulkanCommandListContext::GetDescriptorPoolSetContainer()
	{
		if (!CurrentDescriptorPoolSetContainer)
			CurrentDescriptorPoolSetContainer = &Device.GetDescriptorPoolsManager().AcquirePoolSetContainer();
		return *CurrentDescriptorPoolSetContainer;
	}

	void FVulkanCommandListContext::AllocateDescriptorSets(const FVulkanDescriptorPoolUsage& Usage,
		std::span<const vk::DescriptorSetLayout> Layouts, std::span<vk::DescriptorSet> OutSets)
	{
		auto* Pool = [&] {
			FVulkanDescriptorTimer Timer(FVulkanDescriptorTimings::PoolLookup);
			auto& Cached = TypedDescriptorPoolSets[Usage.GetTypesUsageID()];
			if (!Cached) Cached = &GetDescriptorPoolSetContainer().AcquireTypedPoolSet(Usage);
			return Cached;
		}();
		Pool->AllocateDescriptorSets(Device, Layouts, OutSets);
	}

	auto FVulkanCommandListContext::Finalize() -> std::unique_ptr<FVulkanPayload>
	{
		CheckRecordingThread();
		// Semaphore-only submissions need no command buffer or restored bindings.
		auto& Payload = CurrentPayload();
		if (!Payload.CommandBuffers.empty())
		{
			auto* Commands = Payload.CommandBuffers.back();
			for (size_t Index = DiagnosticRegions.size(); Index > 0; --Index)
				Commands->EndDiagnosticRegion();
			Commands->End();
		}
		auto Result = std::move(ActivePayload);
		CurrentPhase = EPhase::Wait;
		Result->TimingQueries = std::move(PendingTimingQueries);
		if (CurrentDescriptorPoolSetContainer)
		{
			// Preserve logical bindings, but never select a native set from a sealed recording.
			PendingGfxState->InvalidateDescriptorSets();
			Result->DescriptorPoolSetContainers.push_back(CurrentDescriptorPoolSetContainer);
			TypedDescriptorPoolSets.clear();
			CurrentDescriptorPoolSetContainer = nullptr;
		}
		return Result;
	}

	auto FVulkanCommandListContext::AcquireSynchronousReadbackRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange
	{
		auto& Payload = GetPayload();
		auto Range = Device.GetReadbackArena().AcquireSynchronousReadback(Size, Alignment, Payload.GetSyncPoint());
		Payload.bRequiresSignal = true;
		Payload.RetainAllocation(Range.GetAllocationOwner());
		return Range;
	}

	auto FVulkanCommandListContext::AcquireUploadRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange
	{
		CheckRHIExecutionThread();
		constexpr auto AllocationClass = EVulkanAllocationClassCandidate::TransferUpload;
		auto& Arena = Device.GetUploadArena();
		for (;;)
		{
			auto& Payload = GetPayload();
			FVulkanTransferAcquireResult Result =
				Arena.Acquire(Size, Alignment, Payload.GetSyncPoint());
			if (Result.Range)
			{
				Payload.RetainAllocation(Result.Range.GetAllocationOwner());
				return std::move(Result.Range);
			}
			requiref(Result.WaitSyncPoint.GetState() != ERHIGPUSubmissionState::Invalid,
				"Vulkan transfer arena exhausted without a retireable range: class={}, bytes={}.",
				static_cast<uint32>(AllocationClass), Size);
			GVulkanMemoryBaselineTracker.RecordArenaWait(AllocationClass);
			Device.GetSubmissionCoordinator().WaitForUpload(Result.WaitSyncPoint);
			requiref(Result.WaitOwner.expired(), "Upload range retained outside its recording payload.");
		}
	}

	auto FVulkanCommandListContext::PrepareNewCommandBuffer(FVulkanPayload& InPayload) -> void
	{
		CheckRecordingThread();
		check(InPayload.CommandBuffers.empty());
		if (!Pool) Pool = &Queue->AcquireCommandBufferPool(vk::CommandBufferLevel::ePrimary);
		FVulkanCommandBuffer* NewCmdBuffer = Pool->Create();
		InPayload.CommandBuffers.push_back(NewCmdBuffer);
		NewCmdBuffer->Begin(nullptr, bIndependentPrimary);
		for (const auto& Name : DiagnosticRegions) NewCmdBuffer->BeginDiagnosticRegion(Name);
		RestoreCommandBufferState(*NewCmdBuffer, InPayload);
	}

	auto FVulkanCommandListContext::RestoreCommandBufferState(FVulkanCommandBuffer& CommandBuffer, FVulkanPayload& InPayload) -> void
	{
		const auto Commands = CommandBuffer.GetHandle();
		auto RestorePipeline = [&](auto* Pipeline, const auto& Words) {
			if (!Pipeline) return;
			Pipeline->Bind(CommandBuffer);
			for (const auto& Word : Words)
				Commands.pushConstants(Pipeline->GetPipelineLayout(),
					ToVulkan_ShaderStageFlags(Word.Stages), Word.Offset, 4, Word.Data.data());
		};
		RestorePipeline(PendingGfxState->GetPipelineState(), GraphicsPushConstants);
		RestorePipeline(PendingComputeState->GetPipelineState(), ComputePushConstants);
		for (const auto& [Stream, Binding] : BoundVertexBuffers)
		{
			if (Binding.WriteRange)
			{
				Binding.WriteRange->AddGPUUse(InPayload.GetSyncPoint());
				InPayload.RetainAllocation(Binding.WriteRange);
			}
			const auto* Buffer = FVulkanBuffer::Cast(Binding.Buffer.GetReference());
			CommandBuffer.BindVertexBuffer(Stream, Buffer->GetHandle(), uint64(Binding.Offset) + Buffer->GetBackingOffset());
		}
		if (BoundIndexBuffer)
		{
			if (BoundIndexWriteRange)
			{
				BoundIndexWriteRange->AddGPUUse(InPayload.GetSyncPoint());
				InPayload.RetainAllocation(BoundIndexWriteRange);
			}
			CommandBuffer.BindIndexBuffer(FVulkanBuffer::Cast(BoundIndexBuffer.GetReference())->GetHandle(),
				uint64(BoundIndexBufferOffset) + FVulkanBuffer::Cast(BoundIndexBuffer.GetReference())->GetBackingOffset(),
				DeduceIndexType(BoundIndexBuffer->GetStride()));
		}
	}

	auto FVulkanCommandListContext::GetRecordingSyncPoint() const -> FRHIGPUSyncPointRef
	{
		CheckRecordingThread();
		return ActivePayload ? ActivePayload->GetSyncPoint() : FRHIGPUSyncPointRef{};
	}

	void FVulkanCommandListContext::AddTransitionWait(const FVulkanTransition& Transition)
	{
		const auto& Producer = Transition.ExecutionSignal;
		require(Producer);
		// Several acquires can depend on the same release. A covered wait
		// must not split the commands that already follow it.
		if (ActivePayload && (ActivePayload->HasSyncPoint(Producer)
			|| std::ranges::contains(ActivePayload->CompletionWaits, Producer))) return;
		// Native waits precede every barrier in the acquire prefix. Regress
		// to Wait for a new dependency after work, even in the same scope.
		const bool Extend = Transition.Handoff && CurrentPhase == EPhase::Acquire;
		GetPayload(Extend ? EPhase::Acquire : EPhase::Wait).AddCompletionWait(Producer);
	}

	auto FVulkanCommandListContext::GetPayload(EPhase Phase) -> FVulkanPayload&
	{
		CheckRecordingThread();
		if (Phase < CurrentPhase)
		{
			// Seal the exact prefix without submitting it or ending the logical scope.
			require(ActivePayload && !bIndependentPrimary && !Inheritance);
			require(ActivePayload->CommandBuffers.empty() || !ActivePayload->CommandBuffers.back()->IsInsideRenderPass());
			Device.GetSubmissionCoordinator().EnqueueContext(*this);
		}
		CurrentPhase = Phase;
		auto& Payload = CurrentPayload();
		// Capture after phase rollover. A command may acquire more than
		// one payload (e.g. upload pressure), so never consume the view.
		if (ReplayView)
			for (const auto& Owner : ReplayView->Owners) Payload.Owners.insert(Owner);
		if (Phase >= EPhase::Release) Payload.bRequiresSignal = true;
		return Payload;
	}

	auto FVulkanCommandListContext::CurrentPayload() -> FVulkanPayload&
	{
		require(!Inheritance);
		if (!ActivePayload)
			ActivePayload = std::make_unique<FVulkanPayload>(*Queue, Queue->CreateSyncPoint());
		auto& Payload = *ActivePayload;
		if (ReplayStorageOwner) Payload.Owners.insert(ReplayStorageOwner);
		return Payload;
	}

	auto FVulkanDynamicRHI::RHIGetDefaultContext() -> IRHICommandContext*
	{
		CheckRHIExecutionThread();
		return Device->GetImmediateContext();
	}
} // namespace Durin::VulkanRHI
