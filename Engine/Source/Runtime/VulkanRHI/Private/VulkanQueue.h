#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanCommandBufferPool;
	class FVulkanSemaphore;
	class FVulkanPayload;
	class FVulkanCompletionTracker;
	using FVulkanCompletionToken = uint64;

	// Serializes submissions to one Vulkan queue and tracks its family capabilities.
	class FVulkanQueue
	{
	public:
		FVulkanQueue(FVulkanDevice* InDevice, uint32 InFamilyIndex, uint32 InQueueIndex, FRHIQueueId InId);
		~FVulkanQueue();

		auto AcquireCommandBufferPool(vk::CommandBufferLevel Level) -> FVulkanCommandBufferPool&;
		auto ReleaseCommandBufferPool(FVulkanCommandBufferPool& Pool) -> void;

		auto SubmitPayloads(std::vector<FVulkanPayload*>& Payloads)
			-> FVulkanCompletionToken;

		VULKANRHI_API auto GetHandle() const -> vk::Queue;

		VULKANRHI_API auto GetFamilyIndex() const -> uint32;

		auto GetIndex() const -> uint32;
		auto GetId() const -> FRHIQueueId { return Id; }
		auto GetDevice() const -> FVulkanDevice& { return *Device; }
		auto GetCompletionTracker() const -> FVulkanCompletionTracker& { return *CompletionTracker; }
		auto GetTimelineSemaphore() const -> vk::Semaphore { return TimelineSemaphore; }

	private:
		auto FreePools(vk::CommandBufferLevel Level) -> FVulkanCommandBufferPool*&
		{
			return Level == vk::CommandBufferLevel::ePrimary ? FreePrimary : FreeSecondary;
		}

		std::mutex CommandPoolMutex;
		FVulkanCommandBufferPool* FreePrimary = nullptr;
		FVulkanCommandBufferPool* FreeSecondary = nullptr;
		std::vector<std::unique_ptr<FVulkanCommandBufferPool>> CommandPools;
		vk::Queue Queue;

		uint32 FamilyIndex;
		uint32 QueueIndex;

		FVulkanDevice* Device;
		const FRHIQueueId Id;
		std::unique_ptr<FVulkanCompletionTracker> CompletionTracker;
		vk::Semaphore TimelineSemaphore;
	};
}
