#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "Experimental/RHITransition.h"
#include "RHICompletion.h"
#include "VulkanCommon.h"
#include "VulkanRHIAPI.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;

	// Borrowed only for one ordered replay operation. A split begin validates
	// the same inputs but leaves ownership and access unchanged until end.
	struct FVulkanTransitionBatch
	{
		std::span<const FRHIBufferTransition> Buffers;
		std::span<const FRHITextureTransition> Textures;

		VULKANRHI_API auto Validate(uint32 Family) const -> std::expected<void, std::string>;

		auto Record(uint32 Family, auto&& RecordCommands) const -> std::expected<void, std::string>
		{
			if (auto Result = Validate(Family); !Result) return Result;
			RecordCommands();
			Publish(Family);
			return {};
		}

	private:
		VULKANRHI_API void Publish(uint32 Family) const;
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
