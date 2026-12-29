#pragma once

#include "CoreMinimal.h"

#include "VulkanPlatform.h"

#include "RHI.h"
#include "DynamicRHI.h"

namespace Durin::VulkanRHI
{
	// Extends the portable RHI with native Vulkan handles needed by Vulkan-aware integrations.
	class IVulkanDynamicRHI : public FDynamicRHI
	{
	public:
		virtual auto RHIGetVkDevice() const -> vk::Device = 0;
		virtual auto RHIGetVkInstance() const -> vk::Instance = 0;
		virtual auto RHIGetVkPhysicalDevice() const -> vk::PhysicalDevice = 0;
		// Runs a bounded native integration callback on the current command
		// buffer's owning thread. The handle is borrowed for this call only.
		virtual auto RHIExecuteCommandBufferForBackendIntegration(
			std::function<void(vk::CommandBuffer)> Operation) -> void = 0;
	};
}
