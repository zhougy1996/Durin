#pragma once

#include "CoreMinimal.h"

#include "VulkanPlatform.h"

#include "PCH.VulkanRHI.h"

namespace Durin::VulkanRHI
{
	// Platform eligibility only. Validate each actual surface with ValidatePresentSupport.
	auto SupportsPlatformPresentation(vk::PhysicalDevice Gpu, uint32 QueueFamilyIndex) -> bool;
}
