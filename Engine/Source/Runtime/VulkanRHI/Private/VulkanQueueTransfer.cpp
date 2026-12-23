#include "VulkanQueueTransfer.h"
#include "VulkanDevice.h"
#include "VulkanTransition.h"

namespace Durin::VulkanRHI
{
	auto FVulkanQueueTransfer::Create(FVulkanDevice& Device, const FRHIQueueTransferDesc& Desc,
		bool bUseSynchronization2) -> std::shared_ptr<FVulkanQueueTransfer>
	{
		const auto& Queues = Device.GetQueueCapabilities();
		if (Desc.Source == Desc.Destination || !Device.FindQueue(Desc.Source)
			|| !Device.FindQueue(Desc.Destination) || (Desc.Buffers.empty() && Desc.Textures.empty())) return {};
		if (std::ranges::any_of(Desc.Buffers, [](const auto& Info) { return !Info.Buffer; })
			|| std::ranges::any_of(Desc.Textures, [](const auto& Info) { return !Info.Texture; })) return {};
		const auto Pipeline = [&](FRHIQueueId Id) {
			return Id == Queues.Graphics ? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute;
		};
		FRHITransitionDesc Edge{Pipeline(Desc.Source), Pipeline(Desc.Destination), Desc.Buffers};
		Edge.Infos.append_range(Desc.Textures);
		auto Transition = FVulkanTransition::Create(Device, std::move(Edge), bUseSynchronization2);
		if (!Transition) return {};
		return std::shared_ptr<FVulkanQueueTransfer>(new FVulkanQueueTransfer(Desc, std::move(Transition)));
	}

	FVulkanQueueTransfer::FVulkanQueueTransfer(const FRHIQueueTransferDesc& Desc, std::shared_ptr<FVulkanTransition> Edge)
		: FRHIQueueTransfer(Desc.Source, Desc.Destination, std::move(Edge)) {}

	FVulkanQueueTransfer::~FVulkanQueueTransfer() = default;
}
