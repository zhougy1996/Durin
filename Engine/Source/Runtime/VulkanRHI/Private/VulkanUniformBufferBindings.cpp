#include "VulkanUniformBufferBindings.h"
#include "VulkanContext.h"

namespace Durin::VulkanRHI
{
	auto FVulkanUniformBufferBindings::Resolve(FRHIShaderParameterResource& Parameter) -> void
	{
		const auto It = std::ranges::find_if(Bindings, [&](const FBinding& Binding) {
			return Binding.SetIndex == Parameter.SetIndex && Binding.BindingIndex == Parameter.BindingIndex
				&& Binding.ArrayElement == Parameter.ArrayElement;
		});
		if (!IsUniformBufferResource(Parameter.Resource))
		{
			if (It != Bindings.end()) Bindings.erase(It);
			return;
		}

		const auto& Allocation = static_cast<const FVulkanUniformBuffer&>(*Parameter.Resource).GetAllocation();
		if (It == Bindings.end())
			Bindings.push_back({Parameter.SetIndex, Parameter.BindingIndex, Parameter.ArrayElement, Allocation});
		else
			It->Allocation = Allocation;

		const uint64 Offset = Allocation->Offset + Parameter.Offset;
		requiref(Offset <= UINT32_MAX, "Uniform buffer offset exceeds shader parameter limits.");
		Parameter.Resource = Allocation->Buffer.GetReference();
		Parameter.Offset = static_cast<uint32>(Offset);
	}

	auto FVulkanUniformBufferBindings::RetainAllocations(FVulkanCommandListContext& Context) const -> void
	{
		for (const auto& Binding : Bindings) Context.RetainAllocation(Binding.Allocation);
	}
}
