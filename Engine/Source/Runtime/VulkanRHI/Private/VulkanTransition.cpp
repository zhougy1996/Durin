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
		if (auto Result = ValidateOwnership(Family); !Result) return Result;
		return ValidateAccess();
	}

	auto FVulkanTransitionBatch::ValidateAccess() const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Infos)
			if (auto Result = RHIValidation::CheckTransition(Entry); !Result) return Result;
		return {};
	}

	auto FVulkanTransitionBatch::ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			auto& Tracker = FVulkanBuffer::Cast(Entry.Buffer)->GetStateTracker();
			if (!Tracker.CanUse(Entry.Offset, Entry.Size, Family))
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

	auto FVulkanRecordedAccess::ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Use : Buffers)
			if (!Use.Owner->CanUse(Use.Offset, Use.Size, Family))
				return std::unexpected(std::format("Vulkan buffer use ownership mismatch: offset={}, size={}, family={}.",
					Use.Offset, Use.Size, Family));
		for (const auto& Use : Images)
			if (!Use.Owner->CanUseOwnership(Use.Range, Family))
				return std::unexpected(std::format("Vulkan image use ownership mismatch: mip={}, layer={}, family={}.",
					Use.Range.FirstMip, Use.Range.FirstArrayLayer, Family));
		for (const auto& Barrier : Barriers)
			if (auto Result = FVulkanTransitionBatch{Barrier.Infos}.ValidateOwnership(Family); !Result) return Result;
		return {};
	}

#if ENABLE_RHI_VALIDATION
	void FVulkanRecordedAccess::ReplayValidation(std::vector<RHIValidation::FOperation>& Tail)
	{
		// No ownership changes until the entire chain passes, even with validation off.
		for (auto& Barrier : Barriers)
		{
			RHIValidation::Replay(Barrier.PriorUses);
			const auto Valid = FVulkanTransitionBatch{Barrier.Infos}.ValidateAccess();
			requiref(Valid, "{}", Valid.error());
			for (const auto& Info : Barrier.Infos) RHIValidation::Commit(Info, ERHIPipeline::Graphics);
		}
		RHIValidation::Replay(Tail);
	}
#endif

	void FVulkanRecordedAccess::CommitOwnership(uint32 Family)
	{
		for (const auto& Use : Buffers) require(Use.Owner->Claim(Use.Offset, Use.Size, Family));
		for (const auto& Use : Images) require(Use.Owner->ClaimOwnership(Use.Range, Family));
		for (const auto& Barrier : Barriers) FVulkanTransitionBatch{Barrier.Infos}.CommitBarrier(Family);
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
