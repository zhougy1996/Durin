#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIQueueTransfer.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanTransition;

	// Compatibility for queue-ID callers until RDG migrates to pipeline edges.
	class FVulkanQueueTransfer final : public FRHIQueueTransfer
	{
	public:
		// The sole creation boundary: invalid queue/range descriptions return null.
		VULKANRHI_API static auto Create(FVulkanDevice& Device, const FRHIQueueTransferDesc& Desc,
			bool bUseSynchronization2 = true) -> std::shared_ptr<FVulkanQueueTransfer>;
		VULKANRHI_API ~FVulkanQueueTransfer() override;

	private:
		FVulkanQueueTransfer(const FRHIQueueTransferDesc& Desc, std::shared_ptr<FVulkanTransition> Transition);
	};
}
