#pragma once

#include "CoreMinimal.h"
#include "VulkanPlatform.h"

namespace Durin::VulkanRHI
{
	class IVulkanDynamicRHI;
	class FVulkanDevice;

	using FTestDispatcher = std::remove_cvref_t<decltype(VULKAN_HPP_DEFAULT_DISPATCHER)>;
	auto GetVulkanTestDispatcher() -> FTestDispatcher;
	auto GetVulkanDeviceForTest(IVulkanDynamicRHI& RHI) -> FVulkanDevice*;
	auto GetVulkanDeviceDescriptionForTiming() -> std::string;
	auto GetVulkanDeviceLuidForTiming() -> std::optional<std::array<std::byte, 8>>;

	// Holds compute progress while Test runs on its calling thread. Native gate
	// operations execute through the RHI executor; Release is synchronous.
	auto RunVulkanComputeGateForTesting(
		const std::function<void(const std::function<void()>&)>& Test) -> void;
}
