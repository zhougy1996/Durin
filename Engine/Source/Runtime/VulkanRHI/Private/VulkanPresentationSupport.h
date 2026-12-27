#pragma once

#include "CoreMinimal.h"

#include "VulkanPlatform.h"

namespace Durin::VulkanRHI
{
	auto CreateWindowSurface(void* WindowHandle, vk::Instance Instance) -> vk::SurfaceKHR;

	// Platform eligibility only. Validate each actual surface with ValidatePresentSupport.
	auto SupportsPlatformPresentation(vk::PhysicalDevice Gpu, uint32 QueueFamilyIndex) -> bool;
}
