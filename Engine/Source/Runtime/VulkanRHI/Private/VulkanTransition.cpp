#include "VulkanTransition.h"
#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanTexture.h"
#include "VulkanResourceState.h"

namespace Durin::VulkanRHI
{
	auto FVulkanTransitionBatch::Validate(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Buffers)
		{
			auto& Tracker = FVulkanBuffer::Cast(Entry.Buffer)->GetStateTracker();
			if (!Tracker.GetOwnership().CanUse(Entry.Offset, Entry.Size, Family))
				return std::unexpected(std::format("Vulkan buffer ownership mismatch: resource={}, offset={}, size={}, family={}.",
					static_cast<const void*>(Entry.Buffer), Entry.Offset, Entry.Size, Family));
			ERHIAccess Tracked = ERHIAccess::None;
			if (!Tracker.Validate(Entry.Offset, Entry.Size, Entry.ExpectedBefore, Tracked))
				return std::unexpected(std::format(
					"Vulkan buffer transition state mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Entry.Buffer), Entry.Offset, Entry.Size, static_cast<uint32>(Entry.ExpectedBefore),
					static_cast<uint32>(Tracked), static_cast<uint32>(Entry.RequiredAfter)));
		}
		for (const auto& Entry : Textures)
		{
			const auto& Tracker = static_cast<FVulkanTexture*>(Entry.Texture)->GetStateTracker();
			const auto& Range = Entry.Range;
			if (!Tracker.CanUseOwnership(Range, Family))
				return std::unexpected(std::format(
					"Vulkan texture ownership mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, family={}.",
					static_cast<const void*>(Entry.Texture), static_cast<uint32>(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, Family));
			ERHIAccess Tracked = ERHIAccess::None;
			if (!Tracker.Validate(Range, Entry.ExpectedBefore, Tracked))
				return std::unexpected(std::format(
					"Vulkan texture transition state mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, requested={}.",
					static_cast<const void*>(Entry.Texture), static_cast<uint32>(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, static_cast<uint32>(Entry.ExpectedBefore),
					static_cast<uint32>(Tracked), static_cast<uint32>(Entry.RequiredAfter)));
		}
		return {};
	}

	void FVulkanTransitionBatch::Publish(uint32 Family) const
	{
		for (const auto& Entry : Buffers)
		{
			auto& Tracker = FVulkanBuffer::Cast(Entry.Buffer)->GetStateTracker();
			require(Tracker.GetOwnership().Claim(Entry.Offset, Entry.Size, Family));
			Tracker.Apply(Entry.Offset, Entry.Size, Entry.RequiredAfter);
		}
		for (const auto& Entry : Textures)
		{
			auto& Tracker = static_cast<FVulkanTexture*>(Entry.Texture)->GetStateTracker();
			require(Tracker.ClaimOwnership(Entry.Range, Family));
			Tracker.Apply(Entry.Range, Entry.RequiredAfter);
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
