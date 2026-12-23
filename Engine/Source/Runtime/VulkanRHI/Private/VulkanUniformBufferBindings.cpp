#include "VulkanUniformBufferBindings.h"
#include "VulkanContext.h"

namespace Durin::VulkanRHI
{
	void FVulkanUniformBufferBinding::Resolve(FRHIShaderParameterResource& Parameter)
	{
		if (!IsUniformBufferResource(Parameter.Resource))
		{
			Allocation.reset();
			return;
		}
		Allocation = static_cast<const FVulkanUniformBuffer&>(*Parameter.Resource).GetAllocation();
		const uint64 Offset = Allocation->Offset + Parameter.Offset;
		requiref(Offset <= UINT32_MAX, "Uniform buffer offset exceeds shader parameter limits.");
		Parameter.Resource = Allocation->Buffer.GetReference();
		Parameter.Offset = static_cast<uint32>(Offset);
	}

	void FVulkanUniformBufferBinding::Retain(FVulkanCommandListContext& Context) const
	{
		if (Allocation) Context.RetainAllocation(Allocation);
	}
}
