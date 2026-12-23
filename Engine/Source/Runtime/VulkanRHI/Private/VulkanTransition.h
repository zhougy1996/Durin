#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

#include "RHI.h"
#include "RHIContext.h"

#include "VulkanPlatform.h"

#include "Experimental/RHITransition.h"
#include "RHICompletion.h"
#include "VulkanCommon.h"
#include "VulkanRHIAPI.h"
#include "VulkanResourceState.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanBuffer;
	class FVulkanTexture;

	// Borrowed only for one ordered replay operation. A split begin validates
	// the same inputs but leaves ownership and access unchanged until end.
	struct FVulkanTransitionBatch
	{
		std::span<const FRHITransitionInfo> Infos;

		VULKANRHI_API auto ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>;
		VULKANRHI_API void CommitBarrier(uint32 Family) const;
	};

	// Replay leases keep the captured physical trackers alive across logical buffer renames.
	// No release/acquire can occur within an independent chain or a render pass.
	struct FVulkanRecordedAccess
	{
		struct FImageRange
		{
			FVulkanTextureOwnership* Owner;
			FRHITextureSubresourceRange Range;
		};
		std::vector<FVulkanBufferOwnership*> Buffers;
		std::vector<FImageRange> Images;
		VULKANRHI_API auto ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>;
		void CommitOwnership(uint32 Family);
	};

	class FVulkanTransition final : public FRHITransition
	{
	public:
		FVulkanTransition(FVulkanDevice& InDevice, FRHITransitionDesc Desc);
		~FVulkanTransition() override;
		auto GetOrCreateEvent() -> vk::Event;
		auto GetEvent() const -> vk::Event { return Event; }
		auto BeginOn(FRHIQueueId Queue) -> bool;
		auto EndOn(FRHIQueueId Queue) -> bool;
	private:
		FVulkanDevice& Device;
		vk::Event Event;
		FRHIQueueId Queue{};
		bool bBegun = false;
		bool bEnded = false;
	};
}
