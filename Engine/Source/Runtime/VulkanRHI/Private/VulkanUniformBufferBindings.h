#pragma once

#include "CoreMinimal.h"
#include "RHIShaderParameters.h"
#include "VulkanUniformBuffer.h"

namespace Durin::VulkanRHI
{
	class FVulkanCommandListContext;

	// Captures immutable Uniform allocations at parameter binding; updates require rebinding.
	class FVulkanUniformBufferBinding
	{
	public:
		void Resolve(FRHIShaderParameterResource& Parameter);
		void Retain(FVulkanCommandListContext& Context) const;
	private:
		std::shared_ptr<FVulkanUniformAllocation> Allocation;
	};
}
