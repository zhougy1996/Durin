#pragma once

#include "CoreMinimal.h"
#include "RHIShaderParameters.h"
#include "VulkanUniformBuffer.h"

namespace Durin::VulkanRHI
{
	class FVulkanCommandListContext;

	// Captures immutable Uniform allocations at parameter binding; updates require rebinding.
	class FVulkanUniformBufferBindings
	{
	public:
		auto Resolve(FRHIShaderParameterResource& Parameter) -> void;
		auto RetainAllocations(FVulkanCommandListContext& Context) const -> void;
		auto Clear() -> void { Bindings.clear(); }
	private:
		struct FBinding
		{
			uint32 SetIndex, BindingIndex, ArrayElement;
			std::shared_ptr<FVulkanUniformAllocation> Allocation;
		};
		std::vector<FBinding> Bindings;
	};
}
