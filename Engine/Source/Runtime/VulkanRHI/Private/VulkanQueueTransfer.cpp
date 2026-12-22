#include "VulkanQueueTransfer.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHITransitionResolution.h"
#include "VulkanBuffer.h"
#include "VulkanContext.h"
#include "VulkanViewport.h"
#include "VulkanTexture.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanCompletion.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	struct FVulkanQueueTransfer::FState
	{
		FVulkanDevice& Device;
		FRHIQueueId Source, Destination;
		bool bSync2;
		enum class EPhase { Prepared, Released, Acquired } Phase = EPhase::Prepared;
		FRHIGPUSyncPointRef Signal;
		std::vector<FRHITransitionInfo> Buffers;
		std::vector<FRHITransitionInfo> Textures;
		std::vector<FBufferRHIRef> BufferOwners;
		std::vector<std::shared_ptr<FRHIDynamicBufferWriteRange>> WriteRanges;
		std::vector<FTextureRHIRef> TextureOwners;
		std::vector<vk::BufferMemoryBarrier2> BufferBarriers;
		std::vector<vk::ImageMemoryBarrier2> TextureBarriers;
		std::vector<FVulkanResourceStateMapping> BufferSources, BufferDestinations;
		std::vector<FVulkanResourceStateMapping> TextureSources, TextureDestinations;
		std::vector<uint64> BufferIds, TextureIds;

		auto Emit(vk::CommandBuffer Commands, bool bRelease) const -> void
		{
			auto Buffers = BufferBarriers;
			auto Textures = TextureBarriers;
			for (auto& Barrier : Buffers)
			{
				if (bRelease) Barrier.setDstStageMask({}).setDstAccessMask({});
				else Barrier.setSrcStageMask({}).setSrcAccessMask({});
			}
			for (auto& Barrier : Textures)
			{
				if (bRelease) Barrier.setDstStageMask({}).setDstAccessMask({});
				else
				{
					Barrier.setSrcStageMask({}).setSrcAccessMask({});
					// Shared-family layout transition happens once, on the producer.
					if (Barrier.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED) Barrier.oldLayout = Barrier.newLayout;
				}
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
			vk::PipelineStageFlags SourceStages = bRelease ? vk::PipelineStageFlags{} : vk::PipelineStageFlagBits::eTopOfPipe;
			vk::PipelineStageFlags DestinationStages = bRelease ? vk::PipelineStageFlagBits::eBottomOfPipe : vk::PipelineStageFlags{};
			for (size_t Index = 0; Index < Buffers.size(); ++Index)
			{
				const auto& Barrier = Buffers[Index];
				if (bRelease) SourceStages |= BufferSources[Index].LegacyStageMask;
				else DestinationStages |= BufferDestinations[Index].LegacyStageMask;
				LegacyBuffers.push_back(vk::BufferMemoryBarrier()
					.setSrcAccessMask(bRelease ? BufferSources[Index].LegacyAccessMask : vk::AccessFlags{})
					.setDstAccessMask(bRelease ? vk::AccessFlags{} : BufferDestinations[Index].LegacyAccessMask)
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
					.setDstAccessMask(bRelease ? vk::AccessFlags{} : TextureDestinations[Index].LegacyAccessMask)
					.setOldLayout(Barrier.oldLayout).setNewLayout(Barrier.newLayout)
					.setSrcQueueFamilyIndex(Barrier.srcQueueFamilyIndex).setDstQueueFamilyIndex(Barrier.dstQueueFamilyIndex)
					.setImage(Barrier.image).setSubresourceRange(Barrier.subresourceRange));
			}
			if (!SourceStages) SourceStages = vk::PipelineStageFlagBits::eTopOfPipe;
			if (!DestinationStages) DestinationStages = vk::PipelineStageFlagBits::eBottomOfPipe;
			Commands.pipelineBarrier(SourceStages, DestinationStages, {}, {}, LegacyBuffers, LegacyTextures);
		}
	};

	auto FVulkanQueueTransfer::Create(FVulkanDevice& Device, const FRHIQueueTransferDesc& Desc,
		bool bUseSynchronization2) -> std::shared_ptr<FVulkanQueueTransfer>
	{
		if (Desc.Source == Desc.Destination || !Device.FindQueue(Desc.Source)
			|| !Device.FindQueue(Desc.Destination) || (Desc.Buffers.empty() && Desc.Textures.empty())) return {};
		if (!ValidateBufferTransitions(Desc.Buffers) || !ValidateTextureTransitions(Desc.Textures)) return {};
		return std::shared_ptr<FVulkanQueueTransfer>(new FVulkanQueueTransfer(Device, Desc, bUseSynchronization2));
	}

	FVulkanQueueTransfer::FVulkanQueueTransfer(FVulkanDevice& Device, const FRHIQueueTransferDesc& Desc,
		bool bUseSynchronization2)
		: FRHIQueueTransfer(Desc.Source, Desc.Destination)
		, State(std::make_unique<FState>(Device, Desc.Source, Desc.Destination, bUseSynchronization2 && Device.SupportsSynchronization2()))
	{
		State->Buffers = Desc.Buffers;
		State->Textures = Desc.Textures;
		static std::atomic<uint64> NextId = 1;
		for (const auto& Transition : Desc.Buffers)
		{
			State->BufferOwners.emplace_back(Transition.Buffer);
			State->BufferIds.push_back(NextId.fetch_add(1));
			require(State->BufferIds.back() != 0);
		}
		for (const auto& Transition : Desc.Textures)
		{
			State->TextureOwners.emplace_back(Transition.Texture);
			State->TextureIds.push_back(NextId.fetch_add(1));
			require(State->TextureIds.back() != 0);
		}
	}

	FVulkanQueueTransfer::~FVulkanQueueTransfer() = default;
	auto FVulkanQueueTransfer::GetReleaseSyncPoint() const -> FRHIGPUSyncPointRef { return State->Signal; }

	auto FVulkanQueueTransfer::RecordRelease(FVulkanQueue& Queue, vk::CommandBuffer Commands,
		const FRHIGPUSyncPointRef& SyncPoint) -> void
	{
		CheckRHIExecutionThread();
		require(State->Phase == FState::EPhase::Prepared && Queue.GetId() == State->Source);
		require(State->Device.FindQueue(Queue.GetId()) == &Queue);
		require(Queue.GetCompletionTracker().Owns(SyncPoint) && SyncPoint.GetState() == ERHIGPUSubmissionState::Pending);
		const auto SourceFamily = Queue.GetFamilyIndex();
		const auto DestinationFamily = State->Device.FindQueue(State->Destination)->GetFamilyIndex();
		const bool bSameFamily = SourceFamily == DestinationFamily;
		std::unordered_map<FVulkanBuffer*, FVulkanQueueOwnershipTracker> BufferStates;
		std::unordered_map<FVulkanTexture*, FVulkanTextureOwnership> TextureStates;
		State->BufferBarriers.clear(); State->TextureBarriers.clear();
		State->BufferSources.clear(); State->BufferDestinations.clear();
		State->TextureSources.clear(); State->TextureDestinations.clear();
		for (size_t Index = 0; Index < State->Buffers.size(); ++Index)
		{
			auto& Transition = State->Buffers[Index];
			Transition = RHIPrivate::ResolveTransition(Transition);
			auto* Buffer = FVulkanBuffer::Cast(Transition.Buffer);
			if (const auto& Range = Buffer->GetWriteRange())
			{
				Range->AddGPUUse(SyncPoint);
				State->WriteRanges.push_back(Range);
				Buffer = Buffer->GetBackingBuffer();
				Transition.Buffer = Buffer; // Acquire must use the release's physical version.
			}
			auto& Candidate = BufferStates.try_emplace(Buffer, Buffer->GetStateTracker()).first->second;
			const auto Source = MapVulkanResourceState(Transition.ExpectedBefore);
			const auto Destination = MapVulkanResourceState(Transition.RequiredAfter);
			require(Candidate.Release(Transition.Offset, Transition.Size, SourceFamily, DestinationFamily, State->BufferIds[Index]));
			State->BufferSources.push_back(Source);
			State->BufferDestinations.push_back(Destination);
			State->BufferBarriers.push_back(vk::BufferMemoryBarrier2()
				.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
				.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
				.setSrcQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : SourceFamily)
				.setDstQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : DestinationFamily)
				.setBuffer(Buffer->GetHandle()).setOffset(uint64(Buffer->GetBackingOffset()) + Transition.Offset).setSize(Transition.Size));
		}
		for (size_t Index = 0; Index < State->Textures.size(); ++Index)
		{
			auto& Transition = State->Textures[Index];
			Transition = RHIPrivate::ResolveTransition(Transition);
			auto* Texture = static_cast<FVulkanTexture*>(Transition.Texture);
			auto& Candidate = TextureStates.try_emplace(Texture, Texture->GetStateTracker()).first->second;
			const bool Discard = Transition.bDiscardContents || Transition.ExpectedBefore == ERHIAccess::Discard;
			auto Source = MapVulkanResourceState(Transition.ExpectedBefore);
			if (Discard) Source.Layout = vk::ImageLayout::eUndefined;
			const auto Destination = MapVulkanResourceState(Transition.RequiredAfter);
			require(Candidate.ReleaseOwnership(Transition.Range, SourceFamily, DestinationFamily, State->TextureIds[Index]));
			State->TextureSources.push_back(Source);
			State->TextureDestinations.push_back(Destination);
			State->TextureBarriers.push_back(vk::ImageMemoryBarrier2()
				.setSrcStageMask(Source.StageMask2).setSrcAccessMask(Source.AccessMask2)
				.setDstStageMask(Destination.StageMask2).setDstAccessMask(Destination.AccessMask2)
				.setOldLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Source.Layout)).setNewLayout(FVulkanBackBuffer::ResolveLayout(*Texture, Destination.Layout))
				.setSrcQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : SourceFamily)
				.setDstQueueFamilyIndex(bSameFamily ? VK_QUEUE_FAMILY_IGNORED : DestinationFamily)
				.setImage(Texture->Image).setSubresourceRange({ToVulkanAspectFlags(Transition.Range.Aspects),
					Transition.Range.FirstMip, Transition.Range.NumMips, Transition.Range.FirstArrayLayer, Transition.Range.NumArrayLayers}));
		}
		State->Emit(Commands, true);
		for (auto& [Buffer, Candidate] : BufferStates) Buffer->GetStateTracker() = std::move(Candidate);
		for (auto& [Texture, Candidate] : TextureStates) Texture->GetStateTracker() = std::move(Candidate);
#if ENABLE_RHI_VALIDATION
		auto& Context = *State->Device.GetQueueContext(State->Source);
		const auto Source = State->Source == State->Device.GetQueueCapabilities().Graphics
			? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute;
		Context.RecordValidationTransfer(State->Buffers, Source, RHIValidation::ETransitionPhase::Begin);
		Context.RecordValidationTransfer(State->Textures, Source, RHIValidation::ETransitionPhase::Begin);
#endif
		State->Signal = SyncPoint;
		State->Phase = FState::EPhase::Released;
	}

	auto FVulkanQueueTransfer::RecordAcquire(FVulkanQueue& Queue, vk::CommandBuffer Commands,
		const FRHIGPUSyncPointRef& SyncPoint) -> void
	{
		CheckRHIExecutionThread();
		require(State->Phase == FState::EPhase::Released && Queue.GetId() == State->Destination);
		require(State->Device.FindQueue(Queue.GetId()) == &Queue);
		for (const auto& Range : State->WriteRanges) Range->AddGPUUse(SyncPoint);
		const auto Status = State->Signal.GetState();
		require(Status == ERHIGPUSubmissionState::Pending
			|| Status == ERHIGPUSubmissionState::Submitted || Status == ERHIGPUSubmissionState::Complete);
		const auto SourceFamily = State->Device.FindQueue(State->Source)->GetFamilyIndex();
		const auto DestinationFamily = Queue.GetFamilyIndex();
		std::unordered_map<FVulkanBuffer*, FVulkanQueueOwnershipTracker> BufferStates;
		std::unordered_map<FVulkanTexture*, FVulkanTextureOwnership> TextureStates;
		for (size_t Index = 0; Index < State->Buffers.size(); ++Index)
		{
			const auto& Transition = State->Buffers[Index];
			auto* Buffer = FVulkanBuffer::Cast(Transition.Buffer);
			auto& Candidate = BufferStates.try_emplace(Buffer, Buffer->GetStateTracker()).first->second;
			require(Candidate.Acquire(Transition.Offset, Transition.Size, SourceFamily, DestinationFamily, State->BufferIds[Index]));
		}
		for (size_t Index = 0; Index < State->Textures.size(); ++Index)
		{
			const auto& Transition = State->Textures[Index];
			auto* Texture = static_cast<FVulkanTexture*>(Transition.Texture);
			auto& Candidate = TextureStates.try_emplace(Texture, Texture->GetStateTracker()).first->second;
			require(Candidate.AcquireOwnership(Transition.Range, SourceFamily, DestinationFamily, State->TextureIds[Index]));
		}
		State->Emit(Commands, false);
		for (auto& [Buffer, Candidate] : BufferStates) Buffer->GetStateTracker() = std::move(Candidate);
		for (auto& [Texture, Candidate] : TextureStates) Texture->GetStateTracker() = std::move(Candidate);
#if ENABLE_RHI_VALIDATION
		auto& Context = *State->Device.GetQueueContext(State->Destination);
		const auto Destination = State->Destination == State->Device.GetQueueCapabilities().Graphics
			? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute;
		Context.RecordValidationTransfer(State->Buffers, Destination, RHIValidation::ETransitionPhase::End);
		Context.RecordValidationTransfer(State->Textures, Destination, RHIValidation::ETransitionPhase::End);
#endif
		State->Phase = FState::EPhase::Acquired;
	}
}
