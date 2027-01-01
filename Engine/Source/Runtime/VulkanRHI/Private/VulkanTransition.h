#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "RHITransition.h"

#include "RHI.h"
#include "RHIContext.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"
#include "VulkanCommon.h"
#include "VulkanResourceState.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanBuffer;
	class FVulkanTexture;

	// Replay leases keep the captured physical trackers alive across logical buffer renames.
	// No release/acquire can occur within an independent chain or a render pass.
	class FVulkanRecordedAccess
	{
	public:
		void Record(FVulkanBuffer& Buffer);
		void Record(FVulkanTexture& Texture, FRHITextureSubresourceRange Range);
		void Record(const FRHIResolvedTransitionBatch& Batch);
		void ValidateOwnership(uint32 Family) const;
		void CommitOwnership(uint32 Family) const;

	private:
		struct FImageRange
		{
			FVulkanTextureOwnership* Owner;
			FRHITextureSubresourceRange Range;
		};
		TInlineArray<FVulkanBufferOwnership*, 4> Buffers;
		TInlineArray<FImageRange, 4> Images;
	};

	class FVulkanTransition final : public FRHITransition
	{
	public:
		static auto Create(FVulkanDevice& Device, FRHITransitionDesc Desc,
			bool bUseSynchronization2 = true) -> std::shared_ptr<FVulkanTransition>;
		~FVulkanTransition() override;
		auto GetOrCreateEvent() -> vk::Event;
		auto GetEvent() const -> vk::Event { return Event; }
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
		FRHIQueueId LocalQueue{};
	};
}
