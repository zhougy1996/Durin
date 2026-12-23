#include "VulkanTransition.h"
#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanTexture.h"
#include "VulkanResourceState.h"

namespace Durin::VulkanRHI
{
	auto FVulkanTransitionBatch::ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			const auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
			if (!Entry.Size || Entry.Offset > Buffer->GetSize() || Entry.Size > Buffer->GetSize() - Entry.Offset
				|| (!Buffer->IsUniformPage() && !Buffer->GetStateTracker().CanUse(Family)))
				return std::unexpected(std::format("Vulkan buffer ownership mismatch: resource={}, offset={}, size={}, family={}.",
					static_cast<const void*>(Entry.Buffer), Entry.Offset, Entry.Size, Family));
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
		}
		return {};
	}

	void FVulkanTransitionBatch::CommitBarrier(uint32 Family) const
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
			if (!Buffer->IsUniformPage()) require(Buffer->GetStateTracker().Claim(Family));
		}
		for (const auto& Entry : Infos)
		{
			if (!Entry.Texture) continue;
			auto& Tracker = static_cast<FVulkanTexture*>(Entry.Texture)->GetStateTracker();
			require(Tracker.ClaimOwnership(Entry.Range, Family));
		}
	}

	auto FVulkanRecordedAccess::ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto* Owner : Buffers)
			if (!Owner->CanUse(Family))
				return std::unexpected(std::format("Vulkan buffer use ownership mismatch: owner={}, family={}.",
					static_cast<const void*>(Owner), Family));
		for (const auto& Use : Images)
			if (!Use.Owner->CanUseOwnership(Use.Range, Family))
				return std::unexpected(std::format("Vulkan image use ownership mismatch: mip={}, layer={}, family={}.",
					Use.Range.FirstMip, Use.Range.FirstArrayLayer, Family));
		return {};
	}

	void FVulkanRecordedAccess::CommitOwnership(uint32 Family)
	{
		for (auto* Owner : Buffers) require(Owner->Claim(Family));
		for (const auto& Use : Images) require(Use.Owner->ClaimOwnership(Use.Range, Family));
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
