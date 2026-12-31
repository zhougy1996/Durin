#include "VulkanTransition.h"
#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanTexture.h"
#include "VulkanResourceState.h"
#include "VulkanViewport.h"
#include "VulkanQueue.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	auto FVulkanTransitionBatch::ValidateOwnership(uint32 Family) const -> std::expected<void, std::string>
	{
		for (const auto& Entry : Infos)
		{
			if (!Entry.Buffer) continue;
			const auto* Buffer = FVulkanBuffer::Cast(Entry.Buffer);
			if (!Buffer->IsUniformPage() && !Buffer->GetStateTracker().CanUse(Family))
				return std::unexpected(std::format("Vulkan buffer ownership mismatch: resource={}, family={}.",
					static_cast<const void*>(Entry.Buffer), Family));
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

	auto FVulkanTransition::GetOrCreateEvent() -> vk::Event
	{
		if (!Event) Event = Device.GetHandle().createEvent(vk::EventCreateInfo());
		return Event;
	}

	struct FVulkanTransition::FHandoff
	{
		FVulkanDevice& Device;
		uint32 SourceFamily, DestinationFamily;
		bool bSync2;
		std::vector<FRHITransitionInfo> Textures;
		std::vector<std::shared_ptr<FRHIDynamicBufferWriteRange>> WriteRanges;
		std::vector<vk::BufferMemoryBarrier2> BufferBarriers;
		std::vector<vk::ImageMemoryBarrier2> TextureBarriers;
		std::vector<FVulkanResourceStateMapping> BufferSources, BufferDestinations;
		std::vector<FVulkanResourceStateMapping> TextureSources, TextureDestinations;
		std::vector<FVulkanBufferOwnership*> BufferStates;
		uint64 BufferId = 0;
		std::vector<uint64> TextureIds;

		void Record(vk::CommandBuffer Commands, bool bRelease)
		{
			const bool bSameFamily = SourceFamily == DestinationFamily;
			for (const auto* Owner : BufferStates)
			{
				if (bSameFamily || bRelease) require(Owner->CanUse(SourceFamily));
				else require(Owner->CanAcquire(SourceFamily, DestinationFamily, BufferId));
			}

			// Only cross-family texture transfers need a candidate interval map.
			std::unordered_map<FVulkanTexture*, FVulkanTextureOwnership> Candidates;
			for (size_t Index = 0; Index < Textures.size(); ++Index)
			{
				auto* Texture = static_cast<FVulkanTexture*>(Textures[Index].Texture);
				const auto& Range = Textures[Index].Range;
				auto& Owner = Texture->GetStateTracker();
				if (bSameFamily)
				{
					require(Owner.CanUseOwnership(Range, SourceFamily));
					continue;
				}
				auto& Candidate = Candidates.try_emplace(Texture, Owner).first->second;
				require(bRelease
					? Candidate.ReleaseOwnership(Range, SourceFamily, DestinationFamily, TextureIds[Index])
					: Candidate.AcquireOwnership(Range, SourceFamily, DestinationFamily, TextureIds[Index]));
			}

			Emit(Commands, bRelease);
			if (bSameFamily)
			{
				if (!bRelease) return;
				for (auto* Owner : BufferStates) require(Owner->Claim(SourceFamily));
				for (const auto& Info : Textures)
					require(static_cast<FVulkanTexture*>(Info.Texture)->GetStateTracker().ClaimOwnership(Info.Range, SourceFamily));
				return;
			}
			for (auto* Owner : BufferStates)
				require(bRelease ? Owner->Release(SourceFamily, DestinationFamily, BufferId)
					: Owner->Acquire(SourceFamily, DestinationFamily, BufferId));
			for (auto& [Texture, Candidate] : Candidates) Texture->GetStateTracker() = std::move(Candidate);
		}

		auto Emit(vk::CommandBuffer Commands, bool bRelease) const -> void
		{
			auto Buffers = BufferBarriers;
			auto Textures = TextureBarriers;
			const auto SetScope = [bRelease](auto& Barrier) {
				if (bRelease) Barrier.setDstStageMask({}).setDstAccessMask({});
				else Barrier.setSrcStageMask({}).setSrcAccessMask({});
			};
			for (auto& Barrier : Buffers) SetScope(Barrier);
			for (auto& Barrier : Textures)
			{
				SetScope(Barrier);
				// Within one family the release already changed the layout.
				if (!bRelease && Barrier.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED)
					Barrier.oldLayout = Barrier.newLayout;
			}
			if (bSync2)
			{
				const auto Info = vk::DependencyInfo().setBufferMemoryBarriers(Buffers).setImageMemoryBarriers(Textures);
				if (Device.GetGpuProperties().apiVersion >= VK_API_VERSION_1_3) Commands.pipelineBarrier2(Info);
				else Commands.pipelineBarrier2KHR(Info);
				return;
			}
			std::vector<vk::BufferMemoryBarrier> LegacyBuffers;
			std::vector<vk::ImageMemoryBarrier> LegacyTextures;
			vk::PipelineStageFlags SourceStages{}, DestinationStages{};
			for (size_t Index = 0; Index < Buffers.size(); ++Index)
			{
				const auto& Barrier = Buffers[Index];
				if (bRelease) SourceStages |= BufferSources[Index].LegacyStageMask;
				else DestinationStages |= BufferDestinations[Index].LegacyStageMask;
				LegacyBuffers.push_back(vk::BufferMemoryBarrier()
					.setSrcAccessMask(bRelease ? BufferSources[Index].LegacyAccessMask : vk::AccessFlags{})
					.setDstAccessMask(!bRelease ? BufferDestinations[Index].LegacyAccessMask : vk::AccessFlags{})
					.setSrcQueueFamilyIndex(Barrier.srcQueueFamilyIndex).setDstQueueFamilyIndex(Barrier.dstQueueFamilyIndex)
					.setBuffer(Barrier.buffer).setOffset(Barrier.offset).setSize(Barrier.size));
			}
			for (size_t Index = 0; Index < Textures.size(); ++Index)
			{
				const auto& Barrier = Textures[Index];
				if (bRelease) SourceStages |= TextureSources[Index].LegacyStageMask;
				else DestinationStages |= TextureDestinations[Index].LegacyStageMask;
				LegacyTextures.push_back(vk::ImageMemoryBarrier()
					.setSrcAccessMask(bRelease ? TextureSources[Index].LegacyAccessMask : vk::AccessFlags{})
					.setDstAccessMask(!bRelease ? TextureDestinations[Index].LegacyAccessMask : vk::AccessFlags{})
					.setOldLayout(Barrier.oldLayout).setNewLayout(Barrier.newLayout)
					.setSrcQueueFamilyIndex(Barrier.srcQueueFamilyIndex).setDstQueueFamilyIndex(Barrier.dstQueueFamilyIndex)
					.setImage(Barrier.image).setSubresourceRange(Barrier.subresourceRange));
			}
			if (!SourceStages) SourceStages = vk::PipelineStageFlagBits::eTopOfPipe;
			if (!DestinationStages) DestinationStages = vk::PipelineStageFlagBits::eBottomOfPipe;
			Commands.pipelineBarrier(SourceStages, DestinationStages, {}, {}, LegacyBuffers, LegacyTextures);
		}
	};

	static bool SupportsQueueAccess(FVulkanDevice& Device, ERHIPipeline Source, std::span<const FRHITransitionInfo> Infos)
	{
		constexpr auto GraphicsOnly = ERHIAccess::GraphicsUniformRead | ERHIAccess::GraphicsShaderRead
			| ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead
			| ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead;
		const auto Family = Device.GetComputeQueue()->GetFamilyIndex();
		if (Device.GetQueueFamilyProperties(Family).queueFlags & vk::QueueFlagBits::eGraphics) return true;
		for (const auto& Info : Infos)
		{
			const auto Access = Source == ERHIPipeline::AsyncCompute ? Info.ExpectedBefore : Info.RequiredAfter;
			if (EnumHasAnyFlags(Access, GraphicsOnly)) return false;
		}
		return true;
	}

	auto FVulkanTransition::Create(FVulkanDevice& Device, FRHITransitionDesc Desc, bool bUseSynchronization2)
		-> std::shared_ptr<FVulkanTransition>
	{
		if (!Desc.IsSupported(Device.GetQueueCapabilities())) return {};
		if (Desc.SrcPipeline != Desc.DstPipeline && !Desc.Infos.empty()
			&& !SupportsQueueAccess(Device, Desc.SrcPipeline, Desc.Infos)) return {};
		return std::shared_ptr<FVulkanTransition>(new FVulkanTransition(Device, std::move(Desc), bUseSynchronization2));
	}

	FVulkanTransition::FVulkanTransition(FVulkanDevice& InDevice, FRHITransitionDesc Desc, bool bUseSynchronization2)
		: FRHITransition(std::move(Desc), InDevice.GetQueueCapabilities()), Device(InDevice)
	{
		if (GetInfos().empty() || !IsCrossPipeline()) return;
		const auto Family = [&](ERHIPipeline Pipeline) {
			return (Pipeline == ERHIPipeline::Graphics ? Device.GetGraphicsQueue() : Device.GetComputeQueue())->GetFamilyIndex();
		};
		Handoff = std::make_unique<FHandoff>(Device, Family(GetSrcPipeline()), Family(GetDstPipeline()),
			bUseSynchronization2 && Device.SupportsSynchronization2());
	}

	FVulkanTransition::~FVulkanTransition()
	{
		if (Event) Device.GetHandle().destroyEvent(Event);
	}

	void FVulkanTransition::PrepareHandoff()
	{
		auto& State = *Handoff;
		const auto SourceFamily = State.SourceFamily;
		const auto DestinationFamily = State.DestinationFamily;
		const bool bSameFamily = SourceFamily == DestinationFamily;
		static std::atomic<uint64> NextId = 1;
		// Explicit access pairs were checked at creation.
		if (GetResolvedInfos().data() != GetInfos().data())
			require(SupportsQueueAccess(Device, GetSrcPipeline(), GetResolvedInfos()));
		for (const auto& Transition : GetResolvedInfos())
		{
			if (Transition.Texture)
			{
				State.Textures.push_back(Transition);
				if (!bSameFamily)
				{
					State.TextureIds.push_back(NextId.fetch_add(1));
					require(State.TextureIds.back());
				}
				continue;
			}
			if (!bSameFamily && !State.BufferId)
			{
				State.BufferId = NextId.fetch_add(1);
				require(State.BufferId);
			}
			auto* Buffer = FVulkanBuffer::Cast(Transition.Buffer);
			if (const auto& Range = Buffer->GetWriteRange()) State.WriteRanges.push_back(Range);
			Buffer = Buffer->GetBackingBuffer();
			auto* Owner = &Buffer->GetStateTracker();
			require(!std::ranges::contains(State.BufferStates, Owner));
			State.BufferStates.push_back(Owner);
			const auto Source = MapVulkanResourceState(Transition.ExpectedBefore);
			const auto Destination = MapVulkanResourceState(Transition.RequiredAfter);
			State.BufferSources.push_back(Source);
			State.BufferDestinations.push_back(Destination);
			State.BufferBarriers.push_back(vk::BufferMemoryBarrier2()
				.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
				.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
				.setSrcQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : SourceFamily)
				.setDstQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : DestinationFamily)
				.setBuffer(Buffer->GetHandle()).setOffset(Buffer->GetBackingOffset()).setSize(Buffer->GetSize()));
		}
		for (const auto& Transition : State.Textures)
		{
			auto* Texture = static_cast<FVulkanTexture*>(Transition.Texture);
			const bool Discard = Transition.bDiscardTextureContents || Transition.ExpectedBefore == ERHIAccess::Discard;
			auto Source = MapVulkanResourceState(Transition.ExpectedBefore);
			if (Discard) Source.Layout = vk::ImageLayout::eUndefined;
			const auto Destination = MapVulkanResourceState(Transition.RequiredAfter);
			State.TextureSources.push_back(Source);
			State.TextureDestinations.push_back(Destination);
			State.TextureBarriers.push_back(vk::ImageMemoryBarrier2()
				.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
				.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
				.setOldLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout)).setNewLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout))
				.setSrcQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : SourceFamily)
				.setDstQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : DestinationFamily)
				.setImage(Texture->Image).setSubresourceRange({ToVulkanAspectFlags(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips, Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers}));
		}
	}

	void FVulkanTransition::RecordHandoff(vk::CommandBuffer Commands, bool bRelease, const FRHIGPUSyncPointRef& Point)
	{
		if (bRelease) PrepareHandoff();
		Handoff->Record(Commands, bRelease);
		for (const auto& Range : Handoff->WriteRanges) Range->AddGPUUse(Point);
	}
}
