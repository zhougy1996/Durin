#pragma once

#include "CoreMinimal.h"
#include "VulkanSubmission.h"

namespace Durin::VulkanRHI
{
	// Synthetic recordings still go through the platform batch submission path.
	inline void SubmitTestPayloads(FVulkanSubmissionCoordinator& Coordinator,
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads)
	{
		std::unique_ptr<IRHIPlatformCommandBatch> Batch = std::make_unique<FVulkanPlatformCommandBatch>(std::move(Payloads));
		Coordinator.Submit({&Batch, 1});
		require(!Batch);
		Coordinator.DrainSubmissions();
	}

	inline auto SubmitTestPayload(FVulkanSubmissionCoordinator& Coordinator,
		std::unique_ptr<FVulkanPayload> Payload) -> FRHIGPUSyncPointRef
	{
		const auto Signal = Payload->GetSyncPoint();
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
		Payloads.push_back(std::move(Payload));
		SubmitTestPayloads(Coordinator, std::move(Payloads));
		return Signal;
	}
}
