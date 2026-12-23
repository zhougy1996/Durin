#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIResources.h"
#include "VulkanRHIAPI.h"

namespace Durin::VulkanRHI
{
	struct FVulkanResourceStateMapping
	{
		vk::PipelineStageFlags2 StageMask2{};
		vk::AccessFlags2 AccessMask2{};
		vk::PipelineStageFlags LegacyStageMask{};
		vk::AccessFlags LegacyAccessMask{};
		vk::ImageLayout Layout = vk::ImageLayout::eUndefined;
		bool bTextureCompatible = false;
	};

	VULKANRHI_API auto MapVulkanResourceState(ERHIAccess Access) -> FVulkanResourceStateMapping;
	VULKANRHI_API auto ToVulkanAspectFlags(ERHITextureAspect Aspects) -> vk::ImageAspectFlags;
	VULKANRHI_API auto GetVulkanDescriptorImageLayout(ERHIBindingType BindingType)
		-> vk::ImageLayout;

	// Legacy pipeline barriers share stage masks across the entire call.
	struct FVulkanLegacyStages
	{
		vk::PipelineStageFlags Source{};
		vk::PipelineStageFlags Destination{};
	};

	// Same-queue encoding takes values only. Backing selection, ownership and
	// any unresolved source history belong to the ordered context.
	struct FVulkanBufferBarrier
	{
		vk::Buffer Buffer;
		uint64 Offset, Size;
		FVulkanResourceStateMapping Source, Destination;

		VULKANRHI_API auto EncodeSync2() const -> vk::BufferMemoryBarrier2;
		VULKANRHI_API auto EncodeLegacy(FVulkanLegacyStages& Stages) const -> vk::BufferMemoryBarrier;
	};

	struct FVulkanImageBarrier
	{
		vk::Image Image;
		FRHITextureSubresourceRange Range;
		FVulkanResourceStateMapping Source, Destination;
		bool bDiscardContents;

		VULKANRHI_API auto EncodeSync2() const -> vk::ImageMemoryBarrier2;
		VULKANRHI_API auto EncodeLegacy(FVulkanLegacyStages& Stages) const -> vk::ImageMemoryBarrier;
	};

	// One owner per exclusive backing, including a logical slice of a shared page.
	class FVulkanBufferOwnership final
	{
	public:
		bool CanUse(uint32 Family) const
		{
			return Family != VK_QUEUE_FAMILY_IGNORED && !PendingId
				&& (Owner == VK_QUEUE_FAMILY_IGNORED || Owner == Family);
		}
		bool Claim(uint32 Family)
		{
			if (!CanUse(Family)) return false;
			Owner = Family;
			return true;
		}
		bool Release(uint32 Source, uint32 Destination, uint64 Id)
		{
			if (Source == Destination || Destination == VK_QUEUE_FAMILY_IGNORED || !Id || !CanUse(Source)) return false;
			Owner = Source;
			PendingId = Id;
			PendingFamily = Destination;
			return true;
		}
		bool CanAcquire(uint32 Source, uint32 Destination, uint64 Id) const
		{
			return Id && Owner == Source && PendingId == Id && PendingFamily == Destination;
		}
		bool Acquire(uint32 Source, uint32 Destination, uint64 Id)
		{
			if (!CanAcquire(Source, Destination, Id)) return false;
			Owner = Destination;
			PendingId = 0;
			PendingFamily = VK_QUEUE_FAMILY_IGNORED;
			return true;
		}

	private:
		uint32 Owner = VK_QUEUE_FAMILY_IGNORED;
		uint32 PendingFamily = VK_QUEUE_FAMILY_IGNORED;
		uint64 PendingId = 0;
	};

	// Texture planes, mips and layers map to intervals of subresource indices.
	class FVulkanQueueOwnershipTracker final
	{
	public:
		struct FRange
		{
			uint64 Offset, Size;
			auto operator==(const FRange&) const -> bool = default;
		};
		VULKANRHI_API explicit FVulkanQueueOwnershipTracker(uint64 Size);
		VULKANRHI_API auto CanUse(uint64 Offset, uint64 Size, uint32 Family) const -> bool;
		VULKANRHI_API auto IsReleased(uint64 Offset, uint64 Size) const -> bool;
		VULKANRHI_API auto Claim(uint64 Offset, uint64 Size, uint32 Family) -> bool;
		VULKANRHI_API auto ReleaseRanges(std::span<const FRange> Ranges, uint32 Source,
			uint32 Destination, uint64 TransferId) -> bool;
		VULKANRHI_API auto AcquireRanges(std::span<const FRange> Ranges, uint32 Source,
			uint32 Destination, uint64 TransferId) -> bool;

	private:
		struct FInterval
		{
			uint64 Offset = 0;
			uint64 Size = 0;
			uint32 Family = VK_QUEUE_FAMILY_IGNORED;
			uint64 TransferId = 0;
		};
		struct FTransfer
		{
			std::vector<FRange> Ranges;
			uint32 Source, Destination;
		};
		auto InBounds(uint64 Offset, uint64 Size) const -> bool;
		auto Assign(uint64 Offset, uint64 Size, uint32 Family, uint64 TransferId) -> void;
		uint64 TotalSize;
		std::vector<FInterval> Intervals;
		std::unordered_map<uint64, FTransfer> Transfers;
	};

	class VULKANRHI_API FVulkanTextureOwnership
	{
	public:
		FVulkanTextureOwnership(uint32 NumMips, uint32 NumLayers);

		auto ClaimOwnership(const FRHITextureSubresourceRange& Range, uint32 Family) -> bool;
		auto CanUseOwnership(const FRHITextureSubresourceRange& Range, uint32 Family) const -> bool;
		auto ReleaseOwnership(const FRHITextureSubresourceRange& Range, uint32 Source,
			uint32 Destination, uint64 TransferId) -> bool;
		auto AcquireOwnership(const FRHITextureSubresourceRange& Range, uint32 Source,
			uint32 Destination, uint64 TransferId) -> bool;

	private:
		auto GetIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> size_t;
		auto GetOwnershipRanges(const FRHITextureSubresourceRange& Range) const
			-> std::vector<FVulkanQueueOwnershipTracker::FRange>;

		uint32 MipCount = 0;
		uint32 LayerCount = 0;
		FVulkanQueueOwnershipTracker Ownership;
	};

} // namespace Durin::VulkanRHI
