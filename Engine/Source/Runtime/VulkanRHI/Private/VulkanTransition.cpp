#include "VulkanTransition.h"
#include "Backend/RHIValidation.h"
#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanTexture.h"
#include "VulkanResourceState.h"

namespace Durin::VulkanRHI
{
	auto FVulkanTransitionBatch::Validate(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			auto& Tracker = FVulkanBuffer::Cast(Entry.Buffer)->GetStateTracker();
			if (!Tracker.CanUse(Entry.Offset, Entry.Size, Family))
				return std::unexpected(std::format("Vulkan buffer ownership mismatch: resource={}, offset={}, size={}, family={}.",
					static_cast<const void*>(Entry.Buffer), Entry.Offset, Entry.Size, Family));
			if (auto Result = RHIValidation::CheckTransition(Entry); !Result) return Result;
		}
		for (const auto& Entry : Infos)
		{
			if (!Entry.Texture) continue;
			const auto& Tracker = static_cast<FVulkanTexture*>(Entry.Texture)->GetStateTracker();
			const auto& Range = Entry.Range;
			if (!Tracker.CanUseOwnership(Range, Family))
				return std::unexpected(std::format(
					"Vulkan texture ownership mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, family={}.",
					static_cast<const void*>(Entry.Texture), static_cast<uint32>(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, Family));
			if (auto Result = RHIValidation::CheckTransition(Entry); !Result) return Result;
		}
		return {};
	}

	void FVulkanTransitionBatch::CommitBarrier(uint32 Family) const
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			auto& Tracker = FVulkanBuffer::Cast(Entry.Buffer)->GetStateTracker();
			require(Tracker.Claim(Entry.Offset, Entry.Size, Family));
		}
		for (const auto& Entry : Infos)
		{
			if (!Entry.Texture) continue;
			auto& Tracker = static_cast<FVulkanTexture*>(Entry.Texture)->GetStateTracker();
			require(Tracker.ClaimOwnership(Entry.Range, Family));
		}
	}

	FVulkanTransition::FVulkanTransition(FVulkanDevice& InDevice, FRHITransitionDesc Desc)
		: FRHITransition(std::move(Desc)), Device(InDevice) {}

	FVulkanTransition::~FVulkanTransition()
	{
		if (Event) Device.GetHandle().destroyEvent(Event);
	}

	auto FVulkanTransition::GetOrCreateEvent() -> vk::Event
	{
		if (!Event) Event = Device.GetHandle().createEvent(vk::EventCreateInfo());
		return Event;
	}

	auto FVulkanTransition::BeginOn(FRHIQueueId InQueue) -> bool
	{
		if (bBegun || bEnded) return false;
		Queue = InQueue;
		bBegun = true;
		return true;
	}

	auto FVulkanTransition::EndOn(FRHIQueueId InQueue) -> bool
	{
		if (!bBegun || bEnded || Queue != InQueue) return false;
		bEnded = true;
		return true;
	}
}
