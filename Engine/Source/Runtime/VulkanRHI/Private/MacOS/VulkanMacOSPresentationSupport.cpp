#include "VulkanPresentationSupport.h"

namespace Durin::VulkanRHI
{
	auto SupportsPlatformPresentation(vk::PhysicalDevice, uint32) -> bool
	{
		// Vulkan WSI guarantees presentation to any layer for every queue family
		// on Apple platforms with Metal support.
		return true;
	}
}
