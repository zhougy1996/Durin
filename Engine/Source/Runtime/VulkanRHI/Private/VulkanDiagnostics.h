#pragma once

#include "CoreMinimal.h"

#include "VulkanPlatform.h"

namespace Durin::VulkanRHI
{
	VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugUtilsCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
		VkDebugUtilsMessageTypeFlagsEXT,
		const VkDebugUtilsMessengerCallbackDataEXT* CallbackData,
		void*);
} // namespace Durin::VulkanRHI
