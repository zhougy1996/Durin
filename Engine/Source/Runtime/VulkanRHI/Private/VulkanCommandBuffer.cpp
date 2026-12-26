#include "VulkanCommandBuffer.h"
#include "RHICommandList.h"

#include "VulkanDevice.h"
#include "VulkanCompletion.h"
#include "VulkanSubmission.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDiagnostics.h"
#include "VulkanMemory.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	FVulkanCommandBuffer::FVulkanCommandBuffer(FVulkanDevice& InDevice, FVulkanCommandBufferPool* InPool)
		: Device(InDevice)
		, Pool(InPool)
	{
		AllocMemory();
	}

	FVulkanCommandBuffer::~FVulkanCommandBuffer()
	{
		CheckRHIExecutionThread();
		if (State != EState::NotAllocated)
		{
			FreeMemory();
		}
		check(PipelineUses.empty());
	}

	auto FVulkanCommandBuffer::CheckRecordingThread() const -> void
	{
		if (bIndependentPrimary || Pool->GetLevel() == vk::CommandBufferLevel::eSecondary) require(IsExecutingRHICommands());
		else CheckRHIExecutionThread();
	}

	auto FVulkanCommandBuffer::Begin(const vk::CommandBufferInheritanceInfo* Inheritance, bool bIndependent) -> void
	{
		bIndependentPrimary = bIndependent;
		CheckRecordingThread();
		check(State == EState::ReadyForBegin);
		vk::CommandBufferBeginInfo BeginInfo;
		if (Inheritance)
			BeginInfo.setPInheritanceInfo(Inheritance).setFlags(vk::CommandBufferUsageFlagBits::eRenderPassContinue | vk::CommandBufferUsageFlagBits::eOneTimeSubmit);
		Handle.begin(BeginInfo);
		State = EState::IsInsideBegin;
		InvalidateCachedState();
	}

	auto FVulkanCommandBuffer::InvalidateCachedState() -> void
	{
		RecordedPipelines = {};
		RecordedVertexBuffers.clear();
		RecordedIndexBuffer.reset();
		RecordedViewport.reset();
		RecordedScissor.reset();
		RecordedDepthBias.reset();
		for (auto& Binding : RecordedDescriptors)
		{
			Binding.Layout = nullptr;
			Binding.Sets.clear();
			Binding.DynamicOffsets.clear();
		}
	}

	void FVulkanCommandBuffer::PinPipeline(vk::Pipeline Pipeline)
	{
		CheckRecordingThread();
		if (PipelineUses.insert(static_cast<VkPipeline>(Pipeline)).second)
			Device.GetDeferredDeletionQueue().PinPipeline(Pipeline);
	}

	void FVulkanCommandBuffer::ReleasePipelines()
	{
		for (const auto Pipeline : PipelineUses)
			Device.GetDeferredDeletionQueue().UnpinPipeline(Pipeline);
		PipelineUses.clear();
	}

	auto FVulkanCommandBuffer::BindPipeline(vk::PipelineBindPoint BindPoint, vk::Pipeline Pipeline) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		check(BindPoint == vk::PipelineBindPoint::eGraphics || BindPoint == vk::PipelineBindPoint::eCompute);
		auto& Recorded = RecordedPipelines[BindPoint == vk::PipelineBindPoint::eGraphics ? 0 : 1];
		if (Recorded == Pipeline) return;
		{
			Handle.bindPipeline(BindPoint, Pipeline);
		}
		Recorded = Pipeline;
	}

	auto FVulkanCommandBuffer::BindVertexBuffer(uint32 Stream, vk::Buffer Buffer, vk::DeviceSize Offset) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		check(Stream < Device.GetGpuProperties().limits.maxVertexInputBindings);
		if (RecordedVertexBuffers.size() <= Stream) RecordedVertexBuffers.resize(Stream + 1);
		auto& Recorded = RecordedVertexBuffers[Stream];
		const auto Binding = std::make_tuple(Buffer, Offset);
		if (Recorded == Binding) return;
		{
			Handle.bindVertexBuffers(Stream, Buffer, {Offset});
		}
		Recorded = Binding;
	}

	auto FVulkanCommandBuffer::BindIndexBuffer(vk::Buffer Buffer, vk::DeviceSize Offset, vk::IndexType Type) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		const auto Binding = std::make_tuple(Buffer, Offset, Type);
		if (RecordedIndexBuffer && *RecordedIndexBuffer == Binding) return;
		{
			Handle.bindIndexBuffer(Buffer, Offset, Type);
		}
		RecordedIndexBuffer = Binding;
	}

	auto FVulkanCommandBuffer::SetGraphicsDynamicState(const vk::Viewport& Viewport,
		const vk::Rect2D& Scissor, float DepthBiasConstant, float DepthBiasClamp,
		float DepthBiasSlope) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		if (!RecordedViewport || *RecordedViewport != Viewport)
		{
			Handle.setViewport(0, Viewport);
			RecordedViewport = Viewport;
		}
		if (!RecordedScissor || *RecordedScissor != Scissor)
		{
			Handle.setScissor(0, Scissor);
			RecordedScissor = Scissor;
		}
		const std::array DepthBias{DepthBiasConstant, DepthBiasClamp, DepthBiasSlope};
		if (!RecordedDepthBias || *RecordedDepthBias != DepthBias)
		{
			Handle.setDepthBias(DepthBiasConstant, DepthBiasClamp, DepthBiasSlope);
			RecordedDepthBias = DepthBias;
		}
	}

	auto FVulkanCommandBuffer::BindDescriptorSets(vk::PipelineBindPoint BindPoint,
		vk::PipelineLayout Layout, std::span<const vk::DescriptorSet> Sets,
		std::span<const uint32> DynamicOffsets) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		check(BindPoint == vk::PipelineBindPoint::eGraphics || BindPoint == vk::PipelineBindPoint::eCompute);
		auto& Binding = RecordedDescriptors[BindPoint == vk::PipelineBindPoint::eGraphics ? 0 : 1];
		if (Binding.Layout == Layout && std::ranges::equal(Binding.Sets, Sets)
			&& std::ranges::equal(Binding.DynamicOffsets, DynamicOffsets)) return;
		{
			FVulkanDescriptorTimer Timer(FVulkanDescriptorTimings::Bind);
			Handle.bindDescriptorSets(BindPoint, Layout, 0, Sets, DynamicOffsets);
		}
		Binding.Layout = Layout;
		Binding.Sets.assign(Sets.begin(), Sets.end());
		Binding.DynamicOffsets.assign(DynamicOffsets.begin(), DynamicOffsets.end());
	}

	auto FVulkanCommandBuffer::End() -> void
	{
		CheckRecordingThread();
		if (State == EState::HasEnded)
		{
			return;
		}
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		check(DiagnosticRegionDepth == 0);
		Handle.end();
		State = EState::HasEnded;
	}

	auto FVulkanCommandBuffer::AllocMemory() -> void
	{
		check(State == EState::NotAllocated);

		vk::CommandBufferAllocateInfo AllocInfo;
		AllocInfo
			.setCommandPool(Pool->GetHandle())
			.setCommandBufferCount(1)
			.setLevel(Pool->GetLevel());

		Handle = Device.GetHandle().allocateCommandBuffers(AllocInfo)[0];
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Handle,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("CommandBuffer"); });

		State = EState::ReadyForBegin;
	}

	auto FVulkanCommandBuffer::FreeMemory() -> void
	{
		CheckRHIExecutionThread();
		check(State != EState::NotAllocated);
		check(Handle != VK_NULL_HANDLE);
		Device.GetHandle().freeCommandBuffers(Pool->GetHandle(), Handle);
		State = EState::NotAllocated;
	}

	auto FVulkanCommandBuffer::Reset() -> void
	{
		check(State == EState::NeedReset);
		check(Handle != nullptr);
		vk::CommandBufferResetFlags ResetFlags = vk::CommandBufferResetFlagBits::eReleaseResources;
		Handle.reset(ResetFlags);
		DiagnosticRegionDepth = 0;
		State = EState::ReadyForBegin;
	}

	auto FVulkanCommandBuffer::Retire() -> void
	{
		check(IsInRHIExecutionThread() || FVulkanInterruptThread::IsCurrent(Device));
		ReleasePipelines();
		// Only publish the buffer here. vkResetCommandBuffer needs exclusive pool access.
		std::lock_guard Lock(Pool->FreeMutex);
		require(State != EState::NeedReset && State != EState::NotAllocated);
		State = EState::NeedReset;
		NextFree = std::exchange(Pool->FreeHead, this);
	}

	auto FVulkanCommandBuffer::SetSubmitted() -> void
	{
		check(IsInRHIExecutionThread() || FVulkanSubmissionCoordinator::IsSubmissionThread(Device));
		check(State == EState::HasEnded);
		State = EState::Submitted;
	}

	auto FVulkanCommandBuffer::BeginRenderPass(FVulkanRenderPass* InRenderPass, FVulkanFramebuffer* InFramebuffer, std::span<const vk::ClearValue> InClearValues, FName DebugName, vk::SubpassContents Contents) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin);
		Device.GetRHI().GetDebugUtils().InsertNameLabel(Handle, DebugName);
		vk::RenderPassBeginInfo BeginInfo;

		BeginInfo
			.setRenderPass(InRenderPass->GetHandle())
			.setFramebuffer(InFramebuffer->GetHandle())
			.setRenderArea({{0, 0}, InFramebuffer->GetExtent()})
			.setClearValues(InClearValues);

		// Begin render pass
		Handle.beginRenderPass(BeginInfo, Contents);
		State = EState::IsInsideRenderPass;
	}

	auto FVulkanCommandBuffer::EndRenderPass() -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideRenderPass);
		Handle.endRenderPass();
		State = EState::IsInsideBegin;
	}

	auto FVulkanCommandBuffer::BeginDiagnosticRegion(std::string_view Name) -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		if (Device.GetRHI().GetDebugUtils().BeginLabel(Handle, Name))
			++DiagnosticRegionDepth;
	}

	auto FVulkanCommandBuffer::EndDiagnosticRegion() -> void
	{
		CheckRecordingThread();
		check(State == EState::IsInsideBegin || State == EState::IsInsideRenderPass);
		if (DiagnosticRegionDepth == 0) return;
		Device.GetRHI().GetDebugUtils().EndLabel(Handle);
		--DiagnosticRegionDepth;
	}

	FVulkanCommandBufferPool::FVulkanCommandBufferPool(FVulkanDevice& InDevice, vk::CommandBufferLevel InLevel)
		: Level(InLevel), Device(InDevice)
	{
	}

	FVulkanCommandBufferPool::~FVulkanCommandBufferPool()
	{
		require(IsInRHIExecutionThread() || (IsExecutingRHICommands() && CmdBuffers.empty()));
		CmdBuffers.clear();
		Device.GetHandle().destroyCommandPool(Handle);
	}

	auto FVulkanCommandBufferPool::CreatePool(uint32 QueueFamilyIndex) -> void
	{
		require(IsInRHIExecutionThread() || IsExecutingRHICommands());
		vk::CommandPoolCreateInfo CmdPoolInfo;
		CmdPoolInfo
			.setQueueFamilyIndex(QueueFamilyIndex)
			.setFlags(vk::CommandPoolCreateFlagBits::eResetCommandBuffer);

		Handle = Device.GetHandle().createCommandPool(CmdPoolInfo);
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Handle,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("CommandPool"); });
	}

	auto FVulkanCommandBufferPool::Create() -> FVulkanCommandBuffer*
	{
		require(IsInRHIExecutionThread() || IsExecutingRHICommands());
		require(bLeased);
		FVulkanCommandBuffer* Buffer;
		{
			std::lock_guard Lock(FreeMutex);
			Buffer = FreeHead;
			if (Buffer) FreeHead = std::exchange(Buffer->NextFree, nullptr);
		}
		if (Buffer)
		{
			Buffer->Reset();
			GVulkanMemoryBaselineTracker.RecordCommandBufferReuse();
			return Buffer;
		}

		auto& NewBuffer = CmdBuffers.emplace_back(std::make_unique<FVulkanCommandBuffer>(Device, this));
		GVulkanMemoryBaselineTracker.RecordCommandBufferAllocation();
		return NewBuffer.get();
	}
}
