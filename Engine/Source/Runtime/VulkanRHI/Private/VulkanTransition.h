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
		VULKANRHI_API static auto Create(FVulkanDevice& Device, FRHITransitionDesc Desc,
			bool bUseSynchronization2 = true) -> std::shared_ptr<FVulkanTransition>;
		~FVulkanTransition() override;
		auto GetOrCreateEvent() -> vk::Event;
		auto GetEvent() const -> vk::Event { return Event; }
		auto BeginOn(FRHIQueueId Queue) -> bool;
		auto EndOn(FRHIQueueId Queue) -> bool;
	private:
		friend class FVulkanCommandListContext;
		FVulkanTransition(FVulkanDevice& InDevice, FRHITransitionDesc Desc, bool bUseSynchronization2);
		struct FHandoff;
		std::unique_ptr<FHandoff> Handoff;
		void PrepareHandoff();
		void RecordHandoff(vk::CommandBuffer Commands, bool bRelease, const FRHIGPUSyncPointRef& Point);
		FRHIGPUSyncPointRef ExecutionSignal;
		FVulkanDevice& Device;
		vk::Event Event;
		FRHIQueueId Queue{};
		bool bBegun = false;
		bool bEnded = false;
	};
}
