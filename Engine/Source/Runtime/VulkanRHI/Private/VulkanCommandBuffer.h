#pragma once

#include "CoreMinimal.h"
#include "RHIBreadcrumbs.h"

#include "VulkanPlatform.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanRenderPass;
	class FVulkanFramebuffer;
	class FVulkanCommandListContext;
	class FVulkanSemaphore;
	class FVulkanQueue;

	class FVulkanCommandBufferPool;
	class FVulkanCommandBufferManager;

	// Tracks a Vulkan command buffer through recording, submission, and completion states.
	class FVulkanCommandBuffer
	{
	public:
		FVulkanCommandBuffer(FVulkanDevice& InDevice, FVulkanCommandBufferPool* InPool);

		~FVulkanCommandBuffer();

		auto Begin(const vk::CommandBufferInheritanceInfo* Inheritance = nullptr, bool bIndependent = false) -> void;
		auto InvalidateCachedState() -> void;
		void PinPipeline(vk::Pipeline Pipeline);
		auto BindPipeline(vk::PipelineBindPoint BindPoint, vk::Pipeline Pipeline) -> void;
		auto BindVertexBuffer(uint32 Stream, vk::Buffer Buffer, vk::DeviceSize Offset) -> void;
		auto BindIndexBuffer(vk::Buffer Buffer, vk::DeviceSize Offset, vk::IndexType Type) -> void;

		// Cached state belongs to one recording and is invalidated by Begin().
		auto SetGraphicsDynamicState(const vk::Viewport& Viewport, const vk::Rect2D& Scissor,
			float DepthBiasConstant, float DepthBiasClamp, float DepthBiasSlope) -> void;
		auto BindDescriptorSets(vk::PipelineBindPoint BindPoint, vk::PipelineLayout Layout,
			std::span<const vk::DescriptorSet> Sets, std::span<const uint32> DynamicOffsets) -> void;

		auto End() -> void;

		auto Retire() -> void;
		auto SetSubmitted() -> void;

		auto BeginRenderPass(FVulkanRenderPass* InRenderPass, FVulkanFramebuffer* InFramebuffer, std::span<const vk::ClearValue> InClearValues, FName DebugName, vk::SubpassContents Contents) -> void;
		auto BeginDebugLabel(const FRHIBreadcrumbData& Event) -> void;
		auto BeginDebugLabel(std::string_view Name) -> void { BeginDebugLabel(FRHIBreadcrumbData{Name}); }
		auto EndDebugLabel() -> void;

		auto EndRenderPass() -> void;

		auto GetHandle() const -> vk::CommandBuffer { return Handle; }

		auto IsInsideRenderPass() const -> bool { return State == EState::IsInsideRenderPass; }

		// Enforces the legal recording and submission transitions of a command buffer.
		enum class EState : uint8
		{
			ReadyForBegin,
			IsInsideBegin,
			IsInsideRenderPass,
			HasEnded,
			Submitted,
			NotAllocated,
			NeedReset,
		};

	private:
		auto InsertDebugLabel(FName Name) -> void;
		auto CheckRecordingThread() const -> void;
		auto Reset() -> void;
		auto AllocMemory() -> void;

		auto FreeMemory() -> void;

		FVulkanDevice& Device;

		FVulkanCommandBufferPool* Pool;
		FVulkanCommandBuffer* NextFree = nullptr;

		EState State = EState::NotAllocated;
		bool bIndependentPrimary = false;

		double SubmittedTime = 0.0;

		vk::CommandBuffer Handle;
		// Survives state invalidation and secondary command buffer handoff.
		std::unordered_set<VkPipeline> PipelineUses;
		void ReleasePipelines();
		std::array<vk::Pipeline, 2> RecordedPipelines{};
		std::vector<std::tuple<vk::Buffer, vk::DeviceSize>> RecordedVertexBuffers;
		std::optional<std::tuple<vk::Buffer, vk::DeviceSize, vk::IndexType>> RecordedIndexBuffer;
		std::optional<vk::Viewport> RecordedViewport;
		std::optional<vk::Rect2D> RecordedScissor;
		std::optional<std::array<float, 3>> RecordedDepthBias;
		struct FDescriptorBinding
		{
			vk::PipelineLayout Layout{};
			std::vector<vk::DescriptorSet> Sets;
			std::vector<uint32> DynamicOffsets;
		};
		std::array<FDescriptorBinding, 2> RecordedDescriptors;
		uint32 DebugLabelDepth = 0;

		friend class FVulkanQueue;
		friend class FVulkanCommandBufferPool;
	};

	// Owns command buffers allocated from one Vulkan command pool.
	class FVulkanCommandBufferPool
	{
	public:
		FVulkanCommandBufferPool(FVulkanDevice& InDevice, vk::CommandBufferLevel InLevel = vk::CommandBufferLevel::ePrimary);
		~FVulkanCommandBufferPool();

		auto GetLevel() const -> vk::CommandBufferLevel { return Level; }
		auto GetHandle() const -> vk::CommandPool { return Handle; }

		auto CreatePool(uint32 QueueFamilyIndex) -> void;

		auto Create() -> FVulkanCommandBuffer*;

	private:
		friend class FVulkanQueue;
		friend class FVulkanCommandBuffer;
		FVulkanCommandBufferPool* NextFreePool = nullptr;
		bool bLeased = false;
		vk::CommandBufferLevel Level;
		vk::CommandPool Handle;

		FVulkanDevice& Device;

		std::vector<std::unique_ptr<FVulkanCommandBuffer>> CmdBuffers;
		// Completion may return a buffer while a new context records on this pool.
		std::mutex FreeMutex;
		FVulkanCommandBuffer* FreeHead = nullptr;
	};
}
