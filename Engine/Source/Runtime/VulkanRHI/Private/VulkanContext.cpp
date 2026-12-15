#include "VulkanContext.h"

#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"

#include "RHIResources.h"
#include "RHITransition.h"

#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanCommandBuffer.h"
#include "VulkanCompletion.h"
#include "VulkanGPUTiming.h"
#include "VulkanPipeline.h"
#include "VulkanPendingState.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanViewport.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanBuffer.h"
#include "VulkanUniformBuffer.h"
#include "VulkanTexture.h"
#include "VulkanRHIPrivate.h"
#include "VulkanResourceState.h"
#include "VulkanView.h"
#include "VulkanQueueTransfer.h"
#include "VulkanTransition.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		struct FVulkanSplitBarrierSet final
		{
			std::vector<vk::BufferMemoryBarrier2> Buffers;
			std::vector<vk::ImageMemoryBarrier2> Images;
		};

		auto BuildSplitBarrierSet(const FRHITransition& Transition,
			std::span<const FRHIBufferTransition> BufferVersions, uint32 QueueFamily) -> FVulkanSplitBarrierSet
		{
			FVulkanSplitBarrierSet Result;
			Result.Buffers.reserve(BufferVersions.size());
			for (const auto& Entry : BufferVersions)
			{
				auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
				requiref(Buffer->GetStateTracker().GetOwnership().CanUse(
					Entry.Offset, Entry.Size, QueueFamily),
					"Split buffer range is owned by another queue family or awaiting acquire.");
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Buffer->GetStateTracker().Validate(
					Entry.Offset, Entry.Size, Entry.ExpectedBefore, Tracked),
					"Vulkan split buffer transition state mismatch.");
				const auto Source = Buffer->GetStateTracker().GetBarrierSource(Entry.Offset, Entry.Size);
				const auto Destination = MapVulkanResourceState(Entry.RequiredAfter);
				const uint64 NativeSize = Buffer->GetNativeRangeSize(Entry.Offset, Entry.Size);
				if (!NativeSize) continue;
				Result.Buffers.push_back(vk::BufferMemoryBarrier2()
					.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
					.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setBuffer(Buffer->GetHandle()).setOffset(uint64(Buffer->GetBackingOffset()) + Entry.Offset).setSize(NativeSize));
			}
			Result.Images.reserve(Transition.GetTextureTransitions().size());
			for (const auto& Entry : Transition.GetTextureTransitions())
			{
				auto* Texture = static_cast<FVulkanTexture*>(Entry.Texture);
				requiref(Texture->GetStateTracker().CanUseOwnership(Entry.Range, QueueFamily),
					"Split texture range is owned by another queue family or awaiting acquire.");
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Texture->GetStateTracker().Validate(Entry.Range, Entry.ExpectedBefore, Tracked),
					"Vulkan split texture transition state mismatch.");
				const auto Source = Texture->GetStateTracker().GetBarrierSource(Entry.Range,
					Entry.bDiscardContents || Entry.ExpectedBefore == ERHIAccess::Discard);
				const auto Destination = MapVulkanResourceState(Entry.RequiredAfter);
				Result.Images.push_back(vk::ImageMemoryBarrier2()
					.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
					.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
					.setOldLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout)).setNewLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout))
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setImage(Texture->Image).setSubresourceRange({ToVulkanAspectFlags(Entry.Range.Aspects),
						Entry.Range.FirstMip, Entry.Range.NumMips,
						Entry.Range.FirstArrayLayer, Entry.Range.NumArrayLayers}));
			}
			return Result;
		}
	}
	namespace
	{
		auto GetAttachmentExtent(const FRHITexture* Texture, const FRHITextureView* View) -> FIntPoint
		{
			check(Texture);
			return View ? View->GetExtent() : FIntPoint(Texture->GetSizeX(), Texture->GetSizeY());
		}

		auto ValidateAttachment(const FRHIAttachmentLayout& Layout, const FRHITexture* Texture, const FRHITextureView* View, FIntPoint Extent, const char* Label) -> void
		{
			checkf(Texture != nullptr, "{} attachment texture is null.", Label);
			checkf(Texture->GetFormat() == Layout.Format, "{} attachment format does not match the render target layout.", Label);
			checkf(Texture->GetNumSamples() == Layout.NumSamples, "{} attachment sample count does not match the render target layout.", Label);
			checkf(GetAttachmentExtent(Texture, View) == Extent, "{} attachment extent does not match the render pass extent.", Label);
			checkf(Layout.LoadAction != ERHIRenderTargetLoadAction::Load || Layout.InitialLayout != ERHITextureLayout::Undefined,
				"{} attachment cannot load from an undefined initial layout.", Label);
		}

		auto ValidateRenderPassInfo(const FRHIRenderPassInfo& Info) -> void
		{
			const auto& Layout = Info.RenderTargetLayout;
			checkf(Layout.IsValid(), "Render target layout is invalid.");
			checkf(Layout.NumColorRenderTargets <= MaxSimultaneousRenderTargets, "Render pass color attachment count exceeds the RHI limit.");
			checkf(Layout.NumColorRenderTargets > 0 || Layout.bHasDepthStencil, "Render pass must contain at least one attachment.");
			const auto Extent = Layout.NumColorRenderTargets > 0
				? GetAttachmentExtent(Info.ColorRenderTargets[0], Info.ColorRenderTargetViews[0])
				: GetAttachmentExtent(Info.DepthStencilRenderTarget, Info.DepthStencilRenderTargetView);
			uint8 RasterSamples = 0;
			for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			{
				const auto& Color = Layout.ColorAttachments[Index];
				ValidateAttachment(Color.RenderTarget, Info.ColorRenderTargets[Index], Info.ColorRenderTargetViews[Index], Extent, "Color");
				RasterSamples = RasterSamples == 0 ? Color.RenderTarget.NumSamples : RasterSamples;
				checkf(RasterSamples == Color.RenderTarget.NumSamples, "All primary render attachments must use the same sample count.");
				if (Color.bHasResolveTarget)
				{
					ValidateAttachment(Color.ResolveTarget, Info.ColorResolveTargets[Index], Info.ColorResolveTargetViews[Index], Extent, "Resolve");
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
				ValidateAttachment(Layout.DepthStencilAttachment, Info.DepthStencilRenderTarget, Info.DepthStencilRenderTargetView, Extent, "Depth/stencil");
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

	class FVulkanSecondaryContext final : public FVulkanCommandListContext, public IRHIPlatformRenderPassChild
	{
	public:
		FVulkanSecondaryContext(FVulkanDynamicRHI* RHI, FVulkanDevice& Device, const FVulkanParallelRenderPassState& Pass)
			: FVulkanCommandListContext(RHI, Device, Pass.Queue, vk::CommandBufferLevel::eSecondary)
		{
			ParentSignal = Pass.Signal;
			Secondary = Pool->Create();
			Secondary->Begin(&Pass.Inheritance);
		}

		auto TransferAllocations(FVulkanPayload& Parent) -> void
		{
			for (const auto& Owner : SecondaryAllocations) Parent.RetainAllocation(Owner);
		}
		auto GetHandle() const -> vk::CommandBuffer { return Secondary->GetHandle(); }
		auto Seal() -> void { Secondary->End(); }
	};

	auto FVulkanDynamicRHI::RHIPrepareParallelUniforms(std::span<const FRHIShaderParameterResource> Uniforms) -> void
	{
		for (const auto& Parameter : Uniforms)
		{
			const auto& Allocation = static_cast<FVulkanUniformBuffer*>(Parameter.Resource)->GetAllocation();
			Allocation->PrepareRange(Parameter.Offset, Parameter.Size, ERHIAccess::GraphicsUniformRead);
		}
	}

	auto FVulkanDynamicRHI::RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource> Parameters) const -> bool
	{
		// Swapchain descriptors may resolve an acquired image.
		for (const auto& Parameter : Parameters)
		{
			if (!Parameter.Resource) continue;
			const FRHITexture* Texture = nullptr;
			if (Parameter.Resource->GetResourceType() == ERHIResourceType::Texture)
				Texture = static_cast<FRHITexture*>(Parameter.Resource);
			else if (Parameter.Resource->GetResourceType() == ERHIResourceType::TextureView)
				Texture = static_cast<FRHITextureView*>(Parameter.Resource)->GetTexture();
			if (Texture && static_cast<const FVulkanTexture*>(Texture)->HasExternalBacking()) return false;
		}
		return true;
	}

	auto FVulkanDynamicRHI::RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) -> std::unique_ptr<IRHICommandContext>
	{
		return std::make_unique<FVulkanSecondaryContext>(this, *Device, static_cast<const FVulkanParallelRenderPassState&>(Pass));
	}

	auto FVulkanDynamicRHI::RHIFinalizeRenderPassChild(std::unique_ptr<IRHICommandContext>& Context) -> std::unique_ptr<IRHIPlatformRenderPassChild>
	{
		auto* Child = static_cast<FVulkanSecondaryContext*>(Context.get());
		Child->Seal();
		Context.release();
		return std::unique_ptr<IRHIPlatformRenderPassChild>(Child);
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
		, PendingGfxState(std::make_unique<FVulkanPendingGraphicsState>(InDevice, bIndependent || Level == vk::CommandBufferLevel::eSecondary))
		, PendingComputeState(std::make_unique<FVulkanPendingComputeState>(InDevice))
	{
		CheckRHIExecutionThread();
		Pool = &Queue->AcquireCommandBufferPool(Level);
	}

	FVulkanCommandListContext::~FVulkanCommandListContext()
	{
		CheckRHIExecutionThread();
		if (PrimaryParent)
		{
			Device.SetPrimaryTranslationContext(*PrimaryParent, nullptr);
			PrimaryParent->PendingReadbacks.swap(PendingReadbacks);
			PendingGfxState->ExchangeDescriptorCache(*PrimaryParent->PendingGfxState);
			PendingComputeState->ClearDescriptorSetCache();
		}
		for (auto& Readback : PendingReadbacks)
		{
			Readback.Request->Fail();
			Readback.Range.Retire();
		}
		PendingReadbacks.clear();
		// Submitted payloads moved to the completion tracker. Only detached,
		// unsubmitted recordings remain here when the device stops this context.
		for (auto* Payload : Payloads) delete Payload;
		Payloads.clear();
		if (!PendingTimingQueries.empty()) Device.GetGPUTimingManager().Discard(PendingTimingQueries);
		PendingGfxState.reset();
		PendingComputeState.reset();
		// Executed secondaries are retained by the primary payload through retirement.
		// Discarded secondaries were never submitted. Both can be reset on the next lease.
		if (Secondary) Secondary->RetireSecondary();
		Queue->ReleaseCommandBufferPool(*Pool);
	}

	auto FVulkanCommandListContext::CheckRecordingThread() const -> void
	{
		if (Secondary || bIndependentPrimary) require(IsExecutingRHICommands());
		else CheckRHIExecutionThread();
	}

	auto FVulkanCommandListContext::RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void
	{
		CheckRecordingThread();
		if (Secondary)
		{
			if (Owner) SecondaryAllocations.insert(std::move(Owner));
			return;
		}
		ReplayStorageOwner = std::move(Owner);
		// Attach to an open payload now. GetPayload attaches this owner to later native work.
		// Installing a GPU resource lease alone must not reserve a queue signal.
		if (ReplayStorageOwner && HasPendingCommands() && (bIndependentPrimary || !Queue->GetCompletionTracker().HasFailed())) GetPayload();
	}

	auto FVulkanCommandListContext::AcquirePrimary(FVulkanCommandListContext* Root) -> std::unique_ptr<FVulkanCommandListContext>
	{
		CheckRHIExecutionThread();
		require(!Secondary && !TranslationRoot);
		auto Primary = std::make_unique<FVulkanCommandListContext>(RHI, Device, Queue);
		Primary->DiagnosticRegions = DiagnosticRegions;
		// Hand off the ordered queue prefix before reserving work on the new primary.
		if (HasPendingCommands()) Device.GetSubmissionCoordinator().EnqueueContext(*this);
		Primary->bInsideGPUSubmission = bInsideGPUSubmission;
		Primary->PendingReadbacks.swap(PendingReadbacks);
		Primary->PendingGfxState->ExchangeDescriptorCache(*PendingGfxState);
		Primary->PrimaryParent = this;
		Primary->TranslationRoot = Root ? Root : Primary.get();
		Device.SetPrimaryTranslationContext(*this, Primary.get());
		return Primary;
	}

	auto FVulkanCommandListContext::RHIAcquirePrimaryContext() -> std::unique_ptr<IRHICommandContext>
	{
		return AcquirePrimary(nullptr);
	}

	auto FVulkanCommandListContext::RHICanTranslatePrimary(const FRHIRenderPassInfo* Pass) const -> bool
	{
		CheckRHIExecutionThread();
		// The owner enqueues the wait prefix first and attaches the signal
		// after ordered enqueue. Only stable passes on this graphics FIFO qualify.
		if (Secondary || TranslationRoot || bIndependentPrimary
			|| (bInsideGPUSubmission && (!Pass || Queue != Device.GetGraphicsQueue()))
			|| !DiagnosticRegions.empty() || !ActiveTimingQueries.empty() || Queue->GetCompletionTracker().HasFailed()) return false;
		if (!Pass) return true;

		// Workers may validate bindings concurrently. A pass must leave the
		// tracked state unchanged for every subresource, including resolves.
		auto Stable = [](FRHITexture* Target, FRHITextureView* View, const FRHIAttachmentLayout& Layout,
			ERHITextureViewUsage Usage) {
			auto* Texture = static_cast<FVulkanTexture*>(Target);
			if (!Texture || Texture->HasExternalBacking() || (View && View->GetTexture() != Target)) return false;
			const auto Desc = View ? View->GetDesc() : MakeDefaultTextureViewDesc(*Texture, Usage);
			ERHIAccess Tracked = ERHIAccess::None;
			return IsTextureViewDescValid(Texture, Desc) && Layout.FinalAccess != ERHIAccess::Discard
				&& Layout.FinalAccess != ERHIAccess::Tracked
				&& Texture->GetStateTracker().Validate(Desc.Range, Layout.FinalAccess, Tracked, EVulkanAccessCheck::Exact);
		};
		const auto& Layout = Pass->RenderTargetLayout;
		if (Layout.NumColorRenderTargets > MaxSimultaneousRenderTargets) return false;
		for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
		{
			const auto& Color = Layout.ColorAttachments[Index];
			if (!Stable(Pass->ColorRenderTargets[Index], Pass->ColorRenderTargetViews[Index],
				Color.RenderTarget, ERHITextureViewUsage::ColorAttachment)) return false;
			if (Color.bHasResolveTarget && !Stable(Pass->ColorResolveTargets[Index], Pass->ColorResolveTargetViews[Index],
				Color.ResolveTarget, ERHITextureViewUsage::ColorAttachment)) return false;
		}
		return !Layout.bHasDepthStencil || Stable(Pass->DepthStencilRenderTarget, Pass->DepthStencilRenderTargetView,
			Layout.DepthStencilAttachment, ERHITextureViewUsage::DepthStencilAttachment);
	}

	auto FVulkanCommandListContext::RHIAcquireIndependentPrimary(std::span<const FRHIRenderPassInfo* const> Passes)
		-> std::unique_ptr<IRHICommandContext>
	{
		CheckRHIExecutionThread();
		if (HasPendingCommands()) Device.GetSubmissionCoordinator().EnqueueContext(*this);
		// Reserve and begin in queue order. No device context registration,
		// parent descriptor exchange or readback ownership transfer.
		std::unique_ptr<FVulkanCommandListContext> Primary(new FVulkanCommandListContext(
			RHI, Device, Queue, vk::CommandBufferLevel::ePrimary, true));
		Primary->GetCommandBuffer();
		Primary->PreparedPasses.reserve(Passes.size());
		for (const auto* Pass : Passes) Primary->BeginRenderPass(*Pass, {}, nullptr);
		return Primary;
	}

	auto FVulkanCommandListContext::ResolveTranslationQueue(FRHIQueueId Id) -> FVulkanCommandListContext*
	{
		auto* Target = Device.GetQueueContext(Id);
		require(Target);
		if (TranslationRoot && !Target->TranslationRoot)
		{
			require(!TranslationRoot->OtherPrimary);
			TranslationRoot->OtherPrimary = Target->AcquirePrimary(TranslationRoot);
			return TranslationRoot->OtherPrimary.get();
		}
		return Target;
	}

	auto FVulkanCommandListContext::RHIFinalizePrimaryTranslation() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRecordingThread();
		require(bIndependentPrimary || TranslationRoot == this);
		// Descriptor pools created by this chain must survive context release.
		require(NextPreparedPass == PreparedPasses.size());
		if (!PreparedPasses.empty())
			if (auto Pools = PendingGfxState->TakeDescriptorPools()) GetPayload().RetainAllocation(Pools);
		const bool bOther = OtherPrimary && OtherPrimary->HasPendingCommands();
		const bool bCurrent = HasPendingCommands();
		if (!bOther && !bCurrent) return {};
		std::vector<std::unique_ptr<FVulkanPayload>> PayloadsToEnqueue;
		PayloadsToEnqueue.reserve(size_t(bOther) + size_t(bCurrent));
		if (bOther) PayloadsToEnqueue.push_back(OtherPrimary->Finalize());
		if (bCurrent) PayloadsToEnqueue.push_back(Finalize());
		return std::make_unique<FVulkanPlatformCommandBatch>(std::move(PayloadsToEnqueue));
	}

	auto FVulkanCommandListContext::RHIEnqueuePrimaryTranslation(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void
	{
		Device.GetSubmissionCoordinator().EnqueueTranslation(static_cast<FVulkanPlatformCommandBatch&>(*Batch));
	}

	auto FVulkanCommandListContext::RHIGetQueueContext(FRHIQueueId Id) -> IRHICommandContext*
	{
		CheckRHIExecutionThread();
		auto* Target = ResolveTranslationQueue(Id);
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
		auto& Payload = GetPayload();
		for (const auto& Wait : Desc.Waits)
		{
			const auto SyncPoint = Wait;
			const auto State = SyncPoint.GetState();
			auto* Producer = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
			requiref(Producer && Producer->GetCompletionTracker().Owns(SyncPoint)
				&& (State == ERHIGPUSubmissionState::Pending
					|| State == ERHIGPUSubmissionState::Submitted
					|| State == ERHIGPUSubmissionState::Complete),
				"GPU dependency must resolve to live work owned by this device.");
			if (Producer != Queue) Payload.AddCompletionWait(SyncPoint);
			else requiref(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value <= FRHIGPUSyncPointBackend::GetPoint(Payload.GetSyncPoint()).Value,
				"Same-queue dependencies must precede their consumer recording.");
		}
		// Same-queue dependencies use FIFO execution and the recorded resource barriers.
		// Logical batches can share one native payload without extra CPU or GPU waits.
		GetPayload();
		bInsideGPUSubmission = true;
	}

	auto FVulkanCommandListContext::RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void
	{
		CheckRHIExecutionThread();
		requiref(bInsideGPUSubmission, "GPU submission end requires a matching begin.");
		if (Queue != Device.GetGraphicsQueue())
			requiref(DiagnosticRegions.empty() && ActiveTimingQueries.empty(),
				"Diagnostic and timing intervals must close before returning to graphics.");
		requiref(GetPayload().AttachSignal(Signal),
			"GPU submission signal must be unassociated and live.");
		bInsideGPUSubmission = false;
		if (Device.GetQueueCapabilities().Queues.size() > 1)
			Device.GetSubmissionCoordinator().EnqueueContext(*this);
		// Publish completed feedback while later graph batches are still replaying.
		RHIPollReadbacks();
	}

	auto FVulkanCommandListContext::RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void
	{
		auto Native = std::dynamic_pointer_cast<FVulkanQueueTransfer>(Transfer);
		require(Native);
		auto* Context = ResolveTranslationQueue(Native->GetSourceQueue());
		require(Context);
		Context->ReleaseQueueOwnership(Native);
	}

	auto FVulkanCommandListContext::RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void
	{
		auto Native = std::dynamic_pointer_cast<FVulkanQueueTransfer>(Transfer);
		require(Native);
		auto* Context = ResolveTranslationQueue(Native->GetDestinationQueue());
		require(Context);
		Context->AcquireQueueOwnership(Native);
	}

	auto FVulkanCommandListContext::ReleaseQueueOwnership(const std::shared_ptr<FVulkanQueueTransfer>& Transfer) -> void
	{
		CheckRHIExecutionThread();
		require(Transfer && PendingAttachmentStates.empty());
		auto& Payload = GetPayload();
		Payload.RetainedTransitions.push_back(Transfer);
		Transfer->RecordRelease(*Queue, GetCommandBuffer()->GetHandle(), Payload.GetSyncPoint());
	}

	auto FVulkanCommandListContext::AcquireQueueOwnership(const std::shared_ptr<FVulkanQueueTransfer>& Transfer) -> void
	{
		CheckRHIExecutionThread();
		require(Transfer && PendingAttachmentStates.empty());
		auto& Payload = GetPayload();
		Payload.RetainedTransitions.push_back(Transfer);
		Payload.AddCompletionWait(Transfer->GetReleaseSyncPoint());
		Transfer->RecordAcquire(*Queue, GetCommandBuffer()->GetHandle(), Payload.GetSyncPoint());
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
		PendingGfxState->ClearDescriptorSetCache();
		PendingComputeState->ClearDescriptorSetCache();
		Device.GetPipelineManager().TrimUnusedPipelineStates();
	}

	auto FVulkanCommandListContext::RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRHIExecutionThread();
		return Device.GetSubmissionCoordinator().FinalizePendingContexts(this);
	}

	auto FVulkanCommandListContext::RHISubmitCommandLists(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void
	{
		Device.GetSubmissionCoordinator().SubmitFinalizedBatch(
			std::unique_ptr<FVulkanPlatformCommandBatch>(static_cast<FVulkanPlatformCommandBatch*>(Batch.release())));
	}

	auto FVulkanCommandListContext::RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch>
	{
		CheckRHIExecutionThread();
		// Only the graphics point paces frame reuse. Resource retirement retains its multi-queue prerequisites.
		FrameEndSignal = GetPayload().GetSyncPoint();
		return RHIFinalizePendingCommands();
	}

	auto FVulkanCommandListContext::RHIEndFrame() -> void
	{
		CheckRHIExecutionThread();
		FRHIRetirementPrerequisites FrameUses;
		require(FrameUses.Add(FrameEndSignal));
		Device.GetCurrentFrame().SetRetirementUses(std::move(FrameUses));
		FrameEndSignal = {};
		Pool->FreeUnusedCommandBuffers();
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
		if (bIndependentPrimary)
		{
			require(NextPreparedPass < PreparedPasses.size());
			const auto& Prepared = PreparedPasses[NextPreparedPass++];
			require(Prepared.Info == &RenderPassInfo);
			Device.GetRenderPassManager().BeginRenderPass(*this, Device, GetCommandBuffer(), RenderPassInfo,
				Prepared.RenderPass, Prepared.Framebuffer, DebugName, vk::SubpassContents::eInline);
			return;
		}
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
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.RenderPass.Begin");
		CheckRHIExecutionThread();
		uint32 FallbackAttachments = 0;
		ValidateRenderPassInfo(RenderPassInfo);
		check(PendingAttachmentStates.empty());
		std::vector<FPendingAttachmentState> CandidateStates;
		auto ValidateAndQueue = [&](FRHITexture* Target, FRHITextureView* View,
			const FRHIAttachmentLayout& Attachment, ERHITextureViewUsage Usage, uint32 AttachmentBit) {
			auto* Texture = static_cast<FVulkanTexture*>(Target);
			check(Texture && (!View || View->GetTexture() == Texture));
			const auto Desc = View ? View->GetDesc() : MakeDefaultTextureViewDesc(*Texture, Usage);
			check(Desc.Usage == Usage && IsTextureViewDescValid(Texture, Desc));
			const auto& Range = Desc.Range;
			if (FVulkanBackBuffer::GetBoundRenderingBackBuffer(*Texture))
				FallbackAttachments |= AttachmentBit;
			const ERHIAccess Expected = Attachment.InitialLayout == ERHITextureLayout::Undefined
				? ERHIAccess::Discard : Attachment.InitialAccess;
			ERHIAccess Tracked = ERHIAccess::None;
			const bool PreserveDepthReads = Expected == ERHIAccess::DepthStencilRead && Attachment.FinalAccess == Expected;
			const auto Check = PreserveDepthReads ? EVulkanAccessCheck::Binding : EVulkanAccessCheck::Exact;
			checkf(Texture->GetStateTracker().Validate(Range, Expected, Tracked, Check),
				"Vulkan render-pass attachment state mismatch: resource={}, expected={}, tracked={}, requested={}.",
				static_cast<const void*>(Texture), static_cast<uint32>(Expected),
				static_cast<uint32>(Tracked), static_cast<uint32>(Attachment.FinalAccess));
			const auto Final = PreserveDepthReads
				? Texture->GetStateTracker().Get(ERHITextureAspect::Depth, Range.FirstMip, Range.FirstArrayLayer)
				: Attachment.FinalAccess;
			CandidateStates.push_back({Texture, Range, Final});
		};
		for (uint32 Index = 0; Index < RenderPassInfo.RenderTargetLayout.NumColorRenderTargets; ++Index)
		{
			const FRHIColorAttachmentLayout& Attachment =
				RenderPassInfo.RenderTargetLayout.ColorAttachments[Index];
			ValidateAndQueue(RenderPassInfo.ColorRenderTargets[Index], RenderPassInfo.ColorRenderTargetViews[Index],
				Attachment.RenderTarget, ERHITextureViewUsage::ColorAttachment, 1u << (2 * Index));
			if (Attachment.bHasResolveTarget)
			{
				ValidateAndQueue(RenderPassInfo.ColorResolveTargets[Index], RenderPassInfo.ColorResolveTargetViews[Index],
					Attachment.ResolveTarget, ERHITextureViewUsage::ColorAttachment, 2u << (2 * Index));
			}
		}
		if (RenderPassInfo.RenderTargetLayout.bHasDepthStencil)
		{
			ValidateAndQueue(RenderPassInfo.DepthStencilRenderTarget, RenderPassInfo.DepthStencilRenderTargetView,
				RenderPassInfo.RenderTargetLayout.DepthStencilAttachment, ERHITextureViewUsage::DepthStencilAttachment, 0);
		}
		// Pass names are deliberately excluded from render-pass identity and only annotate GPU work.
		FVulkanRenderPassManager& RenderPassManager = Device.GetRenderPassManager();
		FVulkanRenderPass* RenderPass = RenderPassManager.GetOrCreateRenderPass(RenderPassInfo.RenderTargetLayout, FallbackAttachments);
		FVulkanFramebuffer* Framebuffer = RenderPassManager.GetOrCreateFrameBuffer(RenderPassInfo, *RenderPass);
		if (bIndependentPrimary)
		{
			PreparedPasses.push_back({&RenderPassInfo, RenderPass, Framebuffer});
			return;
		}
		if (Parallel)
		{
			Parallel->Inheritance.setRenderPass(RenderPass->GetHandle()).setSubpass(0).setFramebuffer(Framebuffer->GetHandle());
			Parallel->Queue = Queue;
			Parallel->Signal = GetPayload().GetSyncPoint();
		}
		RenderPassManager.BeginRenderPass(*this, Device, GetCommandBuffer(), RenderPassInfo, RenderPass, Framebuffer, DebugName,
			Parallel ? vk::SubpassContents::eSecondaryCommandBuffers : vk::SubpassContents::eInline);
		PendingAttachmentStates = std::move(CandidateStates);
	}

	auto FVulkanCommandListContext::RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
		std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void
	{
		auto& Payload = GetPayload();
		auto* Primary = GetCommandBuffer();
		std::vector<vk::CommandBuffer> Handles;
		try
		{
			Handles.reserve(Children.size());
			for (auto& Result : Children)
			{
				auto& Child = static_cast<FVulkanSecondaryContext&>(*Result);
				Handles.push_back(Child.GetHandle());
				Child.TransferAllocations(Payload);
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
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.RenderPass.End");
		CheckRecordingThread();
		Device.GetRenderPassManager().EndRenderPass(GetCommandBuffer());
		for (const FPendingAttachmentState& State : PendingAttachmentStates)
		{
			State.Texture->GetStateTracker().Apply(State.Range, State.FinalAccess);
			if (FVulkanBackBuffer::GetBoundRenderingBackBuffer(*State.Texture)) Device.NotifyDeleted_Image(State.Texture->Image);
		}
		PendingAttachmentStates.clear();
	}

	auto FVulkanCommandListContext::RHICopyBuffer(FRHIBuffer* SourceRHI, FRHIBuffer* DestinationRHI,
		std::span<const FRHIBufferCopyRegion> Regions) -> void
	{
		CheckRecordingThread();
#if DO_CHECK
		const auto ValidationResult = ValidateBufferCopies(SourceRHI, DestinationRHI, Regions);
		checkf(ValidationResult,
			"Invalid Vulkan buffer copy replay: {}", ToString(ValidationResult.error()));
#endif
		auto* Source = FVulkanBuffer::Cast(SourceRHI);
		auto* Destination = FVulkanBuffer::Cast(DestinationRHI);
		std::vector<vk::BufferCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			ERHIAccess Tracked = ERHIAccess::None;
			checkf(Source->GetStateTracker().Validate(Region.SourceOffset, Region.Size,
				ERHIAccess::TransferRead, Tracked), "Vulkan buffer copy source is not in TransferRead.");
			checkf(Destination->GetStateTracker().Validate(Region.DestinationOffset, Region.Size,
				ERHIAccess::TransferWrite, Tracked), "Vulkan buffer copy destination is not in TransferWrite.");
			NativeRegions.emplace_back(Region.SourceOffset, Region.DestinationOffset, Region.Size);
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
		const auto ValidationResult = ValidateBufferToTextureCopies(SourceRHI, DestinationRHI, Regions);
		checkf(ValidationResult,
			"Invalid Vulkan buffer-to-texture replay: {}", ToString(ValidationResult.error()));
#endif
		auto* Source = FVulkanBuffer::Cast(SourceRHI);
		auto* Destination = static_cast<FVulkanTexture*>(DestinationRHI);
		std::vector<vk::BufferImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
#if DO_CHECK
			const auto Footprint = GetBufferTextureCopyFootprint(*Destination, Region);
			checkf(Footprint, "Invalid Vulkan copy footprint: {}", ToString(Footprint.error()));
			ERHIAccess Tracked = ERHIAccess::None;
			checkf(Source->GetStateTracker().Validate(Region.BufferOffset, *Footprint,
				ERHIAccess::TransferRead, Tracked), "Vulkan buffer-to-texture source is not in TransferRead.");
			const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
				Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
			checkf(Destination->GetStateTracker().Validate(Range, ERHIAccess::TransferWrite, Tracked),
				"Vulkan buffer-to-texture destination is not in TransferWrite.");
#endif
			NativeRegions.emplace_back(
				Region.BufferOffset, Region.BufferRowLength, Region.BufferImageHeight,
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
		const auto ValidationResult = ValidateTextureToBufferCopies(SourceRHI, DestinationRHI, Regions);
		checkf(ValidationResult,
			"Invalid Vulkan texture-to-buffer replay: {}", ToString(ValidationResult.error()));
#endif
		auto* Source = static_cast<FVulkanTexture*>(SourceRHI);
		auto* Destination = FVulkanBuffer::Cast(DestinationRHI);
		std::vector<vk::BufferImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
#if DO_CHECK
			const auto Footprint = GetBufferTextureCopyFootprint(*Source, Region);
			checkf(Footprint, "Invalid Vulkan copy footprint: {}", ToString(Footprint.error()));
			ERHIAccess Tracked = ERHIAccess::None;
			const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
				Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
			checkf(Source->GetStateTracker().Validate(Range, ERHIAccess::TransferRead, Tracked),
				"Vulkan texture-to-buffer source is not in TransferRead.");
			checkf(Destination->GetStateTracker().Validate(Region.BufferOffset, *Footprint,
				ERHIAccess::TransferWrite, Tracked), "Vulkan texture-to-buffer destination is not in TransferWrite.");
#endif
			NativeRegions.emplace_back(
				Region.BufferOffset, Region.BufferRowLength, Region.BufferImageHeight,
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
		const auto ValidationResult = ValidateTextureCopies(SourceRHI, DestinationRHI, Regions);
		checkf(ValidationResult,
			"Invalid Vulkan texture copy replay: {}", ToString(ValidationResult.error()));
#endif
		auto* Source = static_cast<FVulkanTexture*>(SourceRHI);
		auto* Destination = static_cast<FVulkanTexture*>(DestinationRHI);
		std::vector<vk::ImageCopy> NativeRegions;
		NativeRegions.reserve(Regions.size());
		for (const auto& Region : Regions)
		{
			ERHIAccess Tracked = ERHIAccess::None;
			const FRHITextureSubresourceRange SourceRange{Region.SourceAspect, Region.SourceMip, 1,
				Region.SourceFirstArrayLayer, Region.NumArrayLayers};
			const FRHITextureSubresourceRange DestinationRange{Region.DestinationAspect,
				Region.DestinationMip, 1, Region.DestinationFirstArrayLayer, Region.NumArrayLayers};
			checkf(Source->GetStateTracker().Validate(SourceRange, ERHIAccess::TransferRead, Tracked),
				"Vulkan texture copy source is not in TransferRead.");
			checkf(Destination->GetStateTracker().Validate(DestinationRange, ERHIAccess::TransferWrite, Tracked),
				"Vulkan texture copy destination is not in TransferWrite.");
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

	auto FVulkanCommandListContext::RHITransitionBuffers(
		std::span<const FRHIBufferTransition> Transitions) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Barriers.Buffers");
		CheckRHIExecutionThread();
		for (const auto& Transition : Transitions)
		{
			RetainWriteRange(FVulkanBuffer::Cast(Transition.Buffer)->GetWriteRange());
			requiref(FVulkanBuffer::Cast(Transition.Buffer)->GetStateTracker().GetOwnership().CanUse(
				Transition.Offset, Transition.Size, Queue->GetFamilyIndex()), "Buffer range is owned by another queue family or awaiting acquire.");
		}
		vk::CommandBuffer CommandBuffer = GetCommandBuffer()->GetHandle();
		const FRHICapabilities* Capabilities = RHI->RHIGetCapabilities();
		check(Capabilities);
		const bool bUseSynchronization2 =
			Capabilities->bSupportsSynchronization2;
		if (bUseSynchronization2)
		{
			std::vector<vk::BufferMemoryBarrier2> Barriers;
			Barriers.reserve(Transitions.size());
			for (const FRHIBufferTransition& Transition : Transitions)
			{
				auto* Buffer = FVulkanBuffer::Cast(Transition.Buffer);
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Buffer->GetStateTracker().Validate(
					Transition.Offset, Transition.Size, Transition.ExpectedBefore, Tracked),
					"Vulkan buffer transition state mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Buffer), Transition.Offset, Transition.Size,
					static_cast<uint32>(Transition.ExpectedBefore), static_cast<uint32>(Tracked),
					static_cast<uint32>(Transition.RequiredAfter));
				const auto Source = Buffer->GetStateTracker().GetBarrierSource(
					Transition.Offset, Transition.Size);
				const FVulkanResourceStateMapping Destination = MapVulkanResourceState(Transition.RequiredAfter);
				const uint64 NativeSize = Buffer->GetNativeRangeSize(Transition.Offset, Transition.Size);
				if (!NativeSize) continue;
				Barriers.push_back(vk::BufferMemoryBarrier2()
					.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
					.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED).setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setBuffer(Buffer->GetHandle()).setOffset(uint64(Buffer->GetBackingOffset()) + Transition.Offset).setSize(NativeSize));
			}
			if (!Barriers.empty()) CommandBuffer.pipelineBarrier2(vk::DependencyInfo().setBufferMemoryBarriers(Barriers));
		}
		else
		{
			std::vector<vk::BufferMemoryBarrier> Barriers;
			vk::PipelineStageFlags SourceStages;
			vk::PipelineStageFlags DestinationStages;
			Barriers.reserve(Transitions.size());
			for (const FRHIBufferTransition& Transition : Transitions)
			{
				auto* Buffer = FVulkanBuffer::Cast(Transition.Buffer);
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Buffer->GetStateTracker().Validate(
					Transition.Offset, Transition.Size, Transition.ExpectedBefore, Tracked),
					"Vulkan buffer transition state mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Buffer), Transition.Offset, Transition.Size,
					static_cast<uint32>(Transition.ExpectedBefore), static_cast<uint32>(Tracked),
					static_cast<uint32>(Transition.RequiredAfter));
				const auto Source = Buffer->GetStateTracker().GetBarrierSource(
					Transition.Offset, Transition.Size);
				const FVulkanResourceStateMapping Destination = MapVulkanResourceState(Transition.RequiredAfter);
				const uint64 NativeSize = Buffer->GetNativeRangeSize(Transition.Offset, Transition.Size);
				if (!NativeSize) continue;
				Barriers.push_back(vk::BufferMemoryBarrier()
					.setSrcAccessMask(Source.LegacyAccessMask).setDstAccessMask(Destination.LegacyAccessMask)
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED).setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setBuffer(Buffer->GetHandle()).setOffset(uint64(Buffer->GetBackingOffset()) + Transition.Offset).setSize(NativeSize));
				SourceStages |= Source.LegacyStageMask;
				DestinationStages |= Destination.LegacyStageMask;
			}
			if (!Barriers.empty()) CommandBuffer.pipelineBarrier(SourceStages, DestinationStages,
				vk::DependencyFlags{}, {}, Barriers, {});
		}
		for (const FRHIBufferTransition& Transition : Transitions)
		{
			require(FVulkanBuffer::Cast(Transition.Buffer)->GetStateTracker().GetOwnership().Claim(
				Transition.Offset, Transition.Size, Queue->GetFamilyIndex()));
			FVulkanBuffer::Cast(Transition.Buffer)->GetStateTracker().Apply(
				Transition.Offset, Transition.Size, Transition.RequiredAfter);
		}
	}

	auto FVulkanCommandListContext::RHIAliasingBarrier(const FRHITransientAliasingBarrier& Handoff) -> void
	{
		CheckRHIExecutionThread();
		require(Handoff.After);
		const vk::MemoryBarrier Barrier(vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
			vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
		GetCommandBuffer()->GetHandle().pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
			vk::PipelineStageFlagBits::eAllCommands, {}, Barrier, {}, {});
	}

	auto FVulkanCommandListContext::RHITransitionTextures(
		std::span<const FRHITextureTransition> Transitions) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Barriers.Textures");
		CheckRHIExecutionThread();
		for (const auto& Transition : Transitions)
			requiref(static_cast<FVulkanTexture*>(Transition.Texture)->GetStateTracker().CanUseOwnership(
				Transition.Range, Queue->GetFamilyIndex()), "Texture range is owned by another queue family or awaiting acquire.");
		vk::CommandBuffer CommandBuffer = GetCommandBuffer()->GetHandle();
		const FRHICapabilities* Capabilities = RHI->RHIGetCapabilities();
		check(Capabilities);
		const bool bUseSynchronization2 =
			Capabilities->bSupportsSynchronization2;
		if (bUseSynchronization2)
		{
			std::vector<vk::ImageMemoryBarrier2> Barriers;
			Barriers.reserve(Transitions.size());
			for (const FRHITextureTransition& Transition : Transitions)
			{
				auto* Texture = static_cast<FVulkanTexture*>(Transition.Texture);
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Texture->GetStateTracker().Validate(Transition.Range, Transition.ExpectedBefore, Tracked),
					"Vulkan texture transition state mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Texture), static_cast<uint32>(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips,
					Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers,
					static_cast<uint32>(Transition.ExpectedBefore), static_cast<uint32>(Tracked),
					static_cast<uint32>(Transition.RequiredAfter));
				const auto Source = Texture->GetStateTracker().GetBarrierSource(
					Transition.Range, Transition.bDiscardContents
						|| Transition.ExpectedBefore == ERHIAccess::Discard);
				const FVulkanResourceStateMapping Destination = MapVulkanResourceState(Transition.RequiredAfter);
				const vk::ImageSubresourceRange Range(ToVulkanAspectFlags(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips,
					Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers);
				Barriers.push_back(vk::ImageMemoryBarrier2()
					.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
					.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
					.setOldLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout)).setNewLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout))
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED).setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setImage(Texture->Image).setSubresourceRange(Range));
			}
			CommandBuffer.pipelineBarrier2(vk::DependencyInfo().setImageMemoryBarriers(Barriers));
		}
		else
		{
			std::vector<vk::ImageMemoryBarrier> Barriers;
			vk::PipelineStageFlags SourceStages;
			vk::PipelineStageFlags DestinationStages;
			Barriers.reserve(Transitions.size());
			for (const FRHITextureTransition& Transition : Transitions)
			{
				auto* Texture = static_cast<FVulkanTexture*>(Transition.Texture);
				ERHIAccess Tracked = ERHIAccess::None;
				checkf(Texture->GetStateTracker().Validate(Transition.Range, Transition.ExpectedBefore, Tracked),
					"Vulkan texture transition state mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Texture), static_cast<uint32>(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips,
					Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers,
					static_cast<uint32>(Transition.ExpectedBefore), static_cast<uint32>(Tracked),
					static_cast<uint32>(Transition.RequiredAfter));
				const auto Source = Texture->GetStateTracker().GetBarrierSource(
					Transition.Range, Transition.bDiscardContents
						|| Transition.ExpectedBefore == ERHIAccess::Discard);
				const FVulkanResourceStateMapping Destination = MapVulkanResourceState(Transition.RequiredAfter);
				const vk::ImageSubresourceRange Range(ToVulkanAspectFlags(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips,
					Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers);
				Barriers.push_back(vk::ImageMemoryBarrier()
					.setSrcAccessMask(Source.LegacyAccessMask).setDstAccessMask(Destination.LegacyAccessMask)
					.setOldLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout)).setNewLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout))
					.setSrcQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED).setDstQueueFamilyIndex(VK_QUEUE_FAMILY_IGNORED)
					.setImage(Texture->Image).setSubresourceRange(Range));
				SourceStages |= Source.LegacyStageMask;
				DestinationStages |= Destination.LegacyStageMask;
			}
			CommandBuffer.pipelineBarrier(SourceStages, DestinationStages,
				vk::DependencyFlags{}, {}, {}, Barriers);
		}
		for (const FRHITextureTransition& Transition : Transitions)
		{
			require(static_cast<FVulkanTexture*>(Transition.Texture)->GetStateTracker().ClaimOwnership(
				Transition.Range, Queue->GetFamilyIndex()));
			static_cast<FVulkanTexture*>(Transition.Texture)->GetStateTracker().Apply(
				Transition.Range, Transition.RequiredAfter);
		}
	}

	auto FVulkanCommandListContext::RHIBeginTransition(
		const std::shared_ptr<FRHITransition>& Transition) -> void
	{
		CheckRHIExecutionThread();
		if (!RHI->RHIGetQueueCapabilities().bSplitBarriers) return;
		auto VulkanTransition = std::dynamic_pointer_cast<FVulkanTransition>(Transition);
		requiref(VulkanTransition, "Vulkan split transition has an incompatible backend object.");
		requiref(VulkanTransition->BeginOn(Queue->GetId()),
			"Vulkan split transition begin is not single-use.");
		VulkanTransition->CaptureBufferVersions();
		for (const auto& Range : VulkanTransition->GetWriteRanges()) RetainWriteRange(Range);
		auto Barriers = BuildSplitBarrierSet(*Transition, VulkanTransition->GetBufferVersions(), Queue->GetFamilyIndex());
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
		if (!RHI->RHIGetQueueCapabilities().bSplitBarriers)
		{
			IRHICommandContext::RHIEndTransition(Transition);
			return;
		}
		auto VulkanTransition = std::dynamic_pointer_cast<FVulkanTransition>(Transition);
		requiref(VulkanTransition && VulkanTransition->GetEvent(),
			"Vulkan split transition end requires its recorded begin.");
		requiref(VulkanTransition->EndOn(Queue->GetId()),
			"Vulkan split transition must end on the physical queue where it began.");
		for (const auto& Range : VulkanTransition->GetWriteRanges()) RetainWriteRange(Range);
		auto Barriers = BuildSplitBarrierSet(*Transition, VulkanTransition->GetBufferVersions(), Queue->GetFamilyIndex());
		const std::array Events{VulkanTransition->GetEvent()};
		const auto EmptyBarrier = vk::MemoryBarrier2().setSrcStageMask(vk::PipelineStageFlagBits2::eAllCommands)
			.setDstStageMask(vk::PipelineStageFlagBits2::eAllCommands);
		const bool bEmpty = Barriers.Buffers.empty() && Barriers.Images.empty();
		const std::array Dependencies{vk::DependencyInfo()
			.setMemoryBarrierCount(bEmpty ? 1u : 0u).setPMemoryBarriers(bEmpty ? &EmptyBarrier : nullptr)
			.setBufferMemoryBarriers(Barriers.Buffers)
			.setImageMemoryBarriers(Barriers.Images)};
		GetCommandBuffer()->GetHandle().waitEvents2(Events, Dependencies);
		for (const auto& Entry : VulkanTransition->GetBufferVersions())
		{
			auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
			require(Buffer->GetStateTracker().GetOwnership().Claim(
				Entry.Offset, Entry.Size, Queue->GetFamilyIndex()));
			Buffer->GetStateTracker().Apply(Entry.Offset, Entry.Size, Entry.RequiredAfter);
		}
		for (const auto& Entry : Transition->GetTextureTransitions())
		{
			auto* Texture = static_cast<FVulkanTexture*>(Entry.Texture);
			require(Texture->GetStateTracker().ClaimOwnership(Entry.Range, Queue->GetFamilyIndex()));
			Texture->GetStateTracker().Apply(Entry.Range, Entry.RequiredAfter);
		}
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
		const std::array Before{FRHIBufferTransition{Range.GetBuffer(), Range.GetOffset(), NumBytes, ERHIAccess::Discard, ERHIAccess::TransferWrite}};
		RHITransitionBuffers(Before);
		const std::array Regions{FRHIBufferCopyRegion{Offset, Range.GetOffset(), NumBytes}};
		RHICopyBuffer(Source, Range.GetBuffer(), Regions);
		const std::array After{FRHIBufferTransition{Range.GetBuffer(), Range.GetOffset(), NumBytes, ERHIAccess::TransferWrite, ERHIAccess::HostRead}};
		RHITransitionBuffers(After);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Readback.SubmitBufferCopy");
			Device.GetSubmissionCoordinator().SubmitPendingContexts(this);
		}
		RetainReadback(std::move(Range), std::move(Request));
	}

	auto FVulkanCommandListContext::TryAcquireReadbackRange(uint64 Size, uint64 Alignment)
		-> FVulkanTransferRange
	{
		CheckRHIExecutionThread();
		constexpr uint64 MaximumReadbackBytes = 64ull * 1024 * 1024;
		uint64 LiveBytes = 0;
		for (const auto& Readback : PendingReadbacks) LiveBytes += Readback.Range.GetSize();
		if (Size > MaximumReadbackBytes - LiveBytes) return {};
		auto& Payload = GetPayload();
		auto Result = Device.GetReadbackArena().Acquire(Size, Alignment, Payload.GetSyncPoint());
		if (Result.Range) Payload.RetainAllocation(Result.Range.GetAllocationOwner());
		return std::move(Result.Range);
	}

	auto FVulkanCommandListContext::RetainReadback(FVulkanTransferRange Range,
		std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void
	{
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
	}

	auto FVulkanCommandListContext::RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void
	{
		CheckRHIExecutionThread();
		const auto Match = std::ranges::find_if(PendingReadbacks,
			[&Request](const auto& Readback) { return Readback.Request.get() == &Request; });
		if (Match == PendingReadbacks.end())
		{
			if (this == Device.GetImmediateContext())
				if (auto* Compute = Device.GetQueueContext(Device.GetComputeQueue()->GetId()); Compute && Compute != this)
					Compute->RHIWaitForBufferReadback(Request);
			return;
		}
		const auto SyncPoint = Match->Range.GetSyncPoint();
		if (auto* Queue = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue))
			Queue->GetCompletionTracker().WaitForSyncPoint(SyncPoint, UINT64_MAX);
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
		if (InShader && InShader->GetFrequency() == EShaderFrequency::Compute)
		{
			PendingComputeState->SetShaderParameters(InShader, InResourceParameters);
			PendingComputeState->ResolveUniformBuffers();
		}
		else
		{
			PendingGfxState->SetShaderParameters(InShader, InResourceParameters);
			PendingGfxState->ResolveUniformBuffers();
		}
	}

	auto FVulkanCommandListContext::RHIDispatch(uint32 GroupCountX,
		uint32 GroupCountY, uint32 GroupCountZ) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Compute.Dispatch");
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
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Compute.DispatchIndirect");
		CheckRHIExecutionThread();
		check(PendingComputeState->GetPipelineState());
		const auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		ERHIAccess Tracked = ERHIAccess::None;
		checkf(Buffer->GetStateTracker().Validate(Offset,
			sizeof(FRHIDispatchIndirectArguments),
			ERHIAccess::IndirectArgumentRead, Tracked, EVulkanAccessCheck::Binding),
			"Indirect dispatch record is not in IndirectArgumentRead access.");
		PendingComputeState->DispatchIndirect(*this, Buffer->GetHandle(), Offset);
	}

	auto FVulkanCommandListContext::ValidateDrawBindings(uint32 VertexCount,
		uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance,
		bool bIndexed) const -> void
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
			uint64 ElementCount = 1;
			uint64 FirstElement = 0;
			if (Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance)
			{
				ElementCount = InstanceCount;
				FirstElement = FirstInstance;
			}
			else if (!bIndexed)
			{
				ElementCount = VertexCount;
				FirstElement = FirstVertex;
			}
			const uint64 RequiredElements = FirstElement + ElementCount;
			checkf(RequiredElements <= (Buffer->GetSize() - It->second.Offset)
				/ Element.Stride,
				"Draw vertex stream {} range exceeds the bound buffer.",
				Element.StreamIndex);
			const auto* VulkanBuffer = FVulkanBuffer::Cast(Buffer);
			const uint64 ValidationOffset = It->second.Offset
				+ FirstElement * Element.Stride;
			const uint64 ValidationSize = ElementCount * Element.Stride;
			checkf(VulkanBuffer->GetNativeRangeSize(ValidationOffset, ValidationSize) == ValidationSize,
				"Draw vertex stream exceeds the mapped discard contents.");
			ERHIAccess Tracked = ERHIAccess::None;
			checkf(VulkanBuffer->GetStateTracker().Validate(ValidationOffset,
				ValidationSize,
				ERHIAccess::VertexBufferRead, Tracked, EVulkanAccessCheck::Binding),
				"Draw vertex stream {} range [{}, {}) is not in VertexBufferRead access.",
				Element.StreamIndex, ValidationOffset,
				ValidationOffset + ValidationSize);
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
			const auto* VulkanIndexBuffer =
				FVulkanBuffer::Cast(BoundIndexBuffer.GetReference());
			const uint64 IndexValidationOffset = BoundIndexBufferOffset
				+ static_cast<uint64>(Arguments.FirstIndex)
					* BoundIndexBuffer->GetStride();
			const uint64 IndexValidationSize =
				static_cast<uint64>(Arguments.IndexCount)
					* BoundIndexBuffer->GetStride();
			checkf(VulkanIndexBuffer->GetNativeRangeSize(IndexValidationOffset, IndexValidationSize) == IndexValidationSize,
				"Indexed draw exceeds the mapped discard contents.");
			ERHIAccess Tracked = ERHIAccess::None;
			checkf(VulkanIndexBuffer->GetStateTracker().Validate(
				IndexValidationOffset,
				IndexValidationSize,
				ERHIAccess::IndexBufferRead, Tracked, EVulkanAccessCheck::Binding),
				"Indexed draw range [{}, {}) is not in IndexBufferRead access.",
				IndexValidationOffset, IndexValidationOffset + IndexValidationSize);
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
		const auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		ERHIAccess Tracked = ERHIAccess::None;
		checkf(Buffer->GetStateTracker().Validate(Offset,
			sizeof(FRHIDrawIndirectArguments),
			ERHIAccess::IndirectArgumentRead, Tracked, EVulkanAccessCheck::Binding),
			"Indirect draw record is not in IndirectArgumentRead access.");
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().drawIndirect(Buffer->GetHandle(), Offset,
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
		const auto* Buffer = FVulkanBuffer::Cast(ArgumentBuffer);
		ERHIAccess Tracked = ERHIAccess::None;
		checkf(Buffer->GetStateTracker().Validate(Offset,
			sizeof(FRHIDrawIndexedIndirectArguments),
			ERHIAccess::IndirectArgumentRead, Tracked, EVulkanAccessCheck::Binding),
			"Indexed indirect draw record is not in IndirectArgumentRead access.");
		PendingGfxState->PrepareForDraw(*this);
		{
			GetCommandBuffer()->GetHandle().drawIndexedIndirect(Buffer->GetHandle(),
				Offset, 1, sizeof(FRHIDrawIndexedIndirectArguments));
		}
	}

	auto FVulkanCommandListContext::GetCommandBuffer() -> FVulkanCommandBuffer*
	{
		CheckRecordingThread();
		if (Secondary) return Secondary;
		FVulkanPayload& Payload = GetPayload();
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
		auto& Payload = GetPayload();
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
		auto& Payload = GetPayload();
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
		if (Secondary) SecondaryAllocations.insert(Owner);
		else GetPayload().RetainAllocation(Owner);
	}

	auto FVulkanCommandListContext::RetainWriteRange(
		const std::shared_ptr<FRHIDynamicBufferWriteRange>& Range) -> void
	{
		if (!Range) return;
		Range->AddGPUUse(Secondary ? ParentSignal : GetPayload().GetSyncPoint());
		RetainAllocation(Range);
	}

	auto FVulkanCommandListContext::RefreshBufferBindings(FRHIBuffer* LogicalBuffer) -> void
	{
		// The suspended parent has sealed its command buffer. Update cached backing
		// references for its next state prologue without opening a new parent payload.
		if (PrimaryParent)
		{
			auto* Buffer = FVulkanBuffer::Cast(LogicalBuffer);
			for (auto& [Stream, Binding] : PrimaryParent->BoundVertexBuffers)
				if (Binding.LogicalBuffer.GetReference() == LogicalBuffer)
				{
					Binding.Buffer = Buffer->GetBackingBuffer();
					Binding.WriteRange = Buffer->GetWriteRange();
				}
			if (PrimaryParent->BoundLogicalIndexBuffer.GetReference() == LogicalBuffer)
			{
				PrimaryParent->BoundIndexBuffer = Buffer->GetBackingBuffer();
				PrimaryParent->BoundIndexWriteRange = Buffer->GetWriteRange();
			}
		}
		for (auto& [Stream, Binding] : BoundVertexBuffers)
			if (Binding.LogicalBuffer.GetReference() == LogicalBuffer)
				RHIBindVertexBuffer(Stream, LogicalBuffer, Binding.Offset);
		if (BoundLogicalIndexBuffer.GetReference() == LogicalBuffer)
			RHIBindIndexBuffer(LogicalBuffer, BoundIndexBufferOffset);
	}

	auto FVulkanCommandListContext::Finalize() -> std::unique_ptr<FVulkanPayload>
	{
		CheckRecordingThread();
		auto* Commands = GetCommandBuffer();
		for (size_t Index = DiagnosticRegions.size(); Index > 0; --Index)
			Commands->EndDiagnosticRegion();
		Commands->End();
		require(Payloads.size() == 1);
		std::unique_ptr<FVulkanPayload> Result(Payloads.front());
		Result->TimingQueries = std::move(PendingTimingQueries);
		Payloads.clear();
		return Result;
	}

	auto FVulkanCommandListContext::AcquireSynchronousReadbackRange(uint64 Size, uint64 Alignment) -> FVulkanTransferRange
	{
		auto& Payload = GetPayload();
		auto Range = Device.GetReadbackArena().AcquireSynchronousReadback(Size, Alignment, Payload.GetSyncPoint());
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
			if (Result.WaitSyncPoint.GetState() == ERHIGPUSubmissionState::Pending)
			{
				auto* Producer = Device.GetQueueContext(FRHIGPUSyncPointBackend::GetPoint(Result.WaitSyncPoint).Queue);
				require(Producer);
				Device.GetSubmissionCoordinator().SubmitPendingContexts(Producer);
			}
			GVulkanMemoryBaselineTracker.RecordArenaWait(AllocationClass);
			Device.GetSubmissionCoordinator().WaitForAllocation(Result.WaitOwner);
		}
	}

	auto FVulkanCommandListContext::PrepareNewCommandBuffer(FVulkanPayload& InPayload) -> void
	{
		CheckRHIExecutionThread();
		check(InPayload.CommandBuffers.empty());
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

	auto FVulkanCommandListContext::GetPayload() -> FVulkanPayload&
	{
		CheckRecordingThread();
		// Currently only support one payload per submit.
		if (Payloads.empty())
		{
			CheckRHIExecutionThread();
			Payloads.reserve(1);
			auto Payload = std::make_unique<FVulkanPayload>(
				*Queue, Queue->GetCompletionTracker().ReserveSyncPoint());
			Payloads.push_back(Payload.release());
		}
		auto& Payload = *Payloads.back();
		if (ReplayStorageOwner && (Payload.ReplayStorageOwners.empty()
			|| Payload.ReplayStorageOwners.back() != ReplayStorageOwner))
			Payload.ReplayStorageOwners.push_back(ReplayStorageOwner);
		return Payload;
	}

	auto FVulkanDynamicRHI::RHIGetDefaultContext() -> IRHICommandContext*
	{
		CheckRHIExecutionThread();
		return Device->GetImmediateContext();
	}

	auto FVulkanDynamicRHI::RHIGetCommandContext(ERHIPipeline Pipeline) const -> IRHICommandContext*
	{
		CheckRHIExecutionThread();
		if (Pipeline != ERHIPipeline::Graphics)
		{
			return nullptr;
		}

		return Device->GetImmediateContext();
	}
} // namespace Durin::VulkanRHI
