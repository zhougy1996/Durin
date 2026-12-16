#include "Backend/RHIValidation.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"

#include "VulkanTestSupport.h"
#include "Backend/RHICompletionBackend.h"
#include "PCH.VulkanRHI.h"
#include "VulkanResourceState.h"
#include "VulkanTransition.h"

#include <barrier>
#include <semaphore>
#include <gtest/gtest.h>

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIContext.h"
#include "RHIGlobals.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "VulkanBuffer.h"
#include "VulkanContext.h"
#include "VulkanQueue.h"
#include "VulkanTexture.h"
#include "VulkanRHIPrivate.h"
#include "VulkanRHITestEnvironment.h"

namespace Durin::VulkanRHI
{
	namespace
	{

		struct FGraphSampleBoundaryParameters final
		{
			std::array<FRDGTextureAccess, 2> Inputs;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureAccessMetadata<FGraphSampleBoundaryParameters, decltype(Inputs)>(
						"Inputs", offsetof(FGraphSampleBoundaryParameters, Inputs))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FGraphSampleBoundaryParameters>(
					"FGraphSampleBoundaryParameters", Members);
				return &Metadata;
			}
		};

		// Publishes test-owned counted Vulkan resources through the production RDG
		// allocation contract without introducing a second ownership path.
		class FTransitionTestRDGAllocator final : public FRDGResourceAllocator
		{
		public:
			FTransitionTestRDGAllocator(FBufferRHIRef InBuffer,
				FTextureRHIRef InTexture)
				: Buffer(std::move(InBuffer)), Texture(std::move(InTexture))
			{
			}

			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				if (Request.Kind == ERDGResourceKind::Texture) Backing.Texture = Texture;
				else Backing.Buffer = Buffer;
				Backing.PhysicalAllocationId = Request.ResourceId + 1;
			}


		private:
			FBufferRHIRef Buffer;
			FTextureRHIRef Texture;
		};
	} // namespace

	TEST(FVulkanQueueOwnershipTests, RequiresExactAcquireAndPreservesUntransferredRanges)
	{
		FVulkanQueueOwnershipTracker State(64);
		ASSERT_TRUE(State.Claim(0, 64, 0));
		ASSERT_TRUE(State.Release(16, 16, 0, 2, 1));
		EXPECT_FALSE(State.CanUse(16, 16, 0));
		EXPECT_FALSE(State.CanUse(16, 16, 2));
		EXPECT_FALSE(State.Acquire(16, 8, 0, 2, 1));
		EXPECT_FALSE(State.Acquire(16, 16, 0, 1, 1));
		EXPECT_FALSE(State.Acquire(16, 16, 1, 2, 1));
		EXPECT_FALSE(State.Acquire(16, 16, 0, 2, 2));
		EXPECT_FALSE(State.Release(16, 16, 0, 2, 2));
		EXPECT_FALSE(State.Claim(16, 16, 0));
		EXPECT_TRUE(State.CanUse(0, 16, 0));
		EXPECT_TRUE(State.CanUse(32, 32, 0));
		ASSERT_TRUE(State.Acquire(16, 16, 0, 2, 1));
		EXPECT_FALSE(State.Acquire(16, 16, 0, 2, 1));
		EXPECT_TRUE(State.CanUse(16, 16, 2));
		EXPECT_FALSE(State.CanUse(0, 64, 0));
		EXPECT_FALSE(State.CanUse(0, 64, 2));
		ASSERT_TRUE(State.Release(16, 16, 2, 0, 3));
		ASSERT_TRUE(State.Acquire(16, 16, 2, 0, 3));
		EXPECT_TRUE(State.CanUse(0, 64, 0));
	}

	TEST(FVulkanQueueOwnershipTests, IndependentTransfersAndInvalidRangesDoNotMutateOwnership)
	{
		FVulkanQueueOwnershipTracker State(64);
		ASSERT_TRUE(State.Release(0, 16, 0, 2, 1));
		ASSERT_TRUE(State.Release(32, 16, 0, 1, 2));
		EXPECT_FALSE(State.Release(16, 16, 0, 1, 1));
		EXPECT_FALSE(State.Release(63, UINT64_MAX, 0, 1, 3));
		EXPECT_FALSE(State.Claim(64, 1, 0));
		EXPECT_FALSE(State.Claim(0, 0, 0));
		EXPECT_FALSE(State.Claim(16, 16, VK_QUEUE_FAMILY_IGNORED));
		ASSERT_TRUE(State.Acquire(32, 16, 0, 1, 2));
		EXPECT_TRUE(State.CanUse(32, 16, 1));
		EXPECT_TRUE(State.IsReleased(0, 16));
		EXPECT_TRUE(State.Claim(16, 16, 2));
		EXPECT_FALSE(State.Claim(16, 16, 0));
	}

	TEST(FVulkanQueueOwnershipTests, ReleasedBufferRejectsEvenDiscardUntilAcquire)
	{
		FVulkanQueueOwnershipTracker State(64);
		ASSERT_TRUE(State.Release(16, 16, 0, 2, 1));
		EXPECT_FALSE(State.CanUse(16, 16, 0));
		EXPECT_TRUE(State.CanUse(0, 16, 0));
		ASSERT_TRUE(State.Acquire(16, 16, 0, 2, 1));
		EXPECT_TRUE(State.CanUse(16, 16, 2));
	}

	TEST(FVulkanQueueOwnershipTests, TextureOwnershipSeparatesAspectsLayersAndMips)
	{
		FVulkanTextureOwnership State(3, 2);
		const FRHITextureSubresourceRange Depth{ERHITextureAspect::Depth, 1, 1, 0, 1};
		ASSERT_TRUE(State.ClaimOwnership(Depth, 0));
		EXPECT_FALSE(State.ClaimOwnership(Depth, 2));
		EXPECT_FALSE(State.ClaimOwnership({ERHITextureAspect::Depth, 0, 3, 0, 2}, 2));
		EXPECT_TRUE(State.ClaimOwnership({ERHITextureAspect::Depth, 0, 1, 0, 1}, 1));
		EXPECT_TRUE(State.ClaimOwnership({ERHITextureAspect::Depth, 1, 1, 1, 1}, 2));
		EXPECT_TRUE(State.ClaimOwnership({ERHITextureAspect::Stencil, 1, 1, 0, 1}, 2));
		EXPECT_FALSE(State.ClaimOwnership({ERHITextureAspect::Color, 2, UINT32_MAX, 0, 1}, 0));
	}

	TEST(FVulkanQueueOwnershipTests, TextureAcquireMustCoverTheEntireReleasedSubresourceSet)
	{
		FVulkanTextureOwnership State(3, 2);
		const auto Aspects = ERHITextureAspect::Depth | ERHITextureAspect::Stencil;
		const FRHITextureSubresourceRange Range{Aspects, 1, 2, 0, 2};
		ASSERT_TRUE(State.ClaimOwnership(Range, 0));
		EXPECT_FALSE(State.AcquireOwnership(Range, 0, 2, 1));
		ASSERT_TRUE(State.ReleaseOwnership(Range, 0, 2, 1));
		EXPECT_FALSE(State.CanUseOwnership({ERHITextureAspect::Depth, 1, 1, 0, 1}, 0));
		EXPECT_FALSE(State.CanUseOwnership(Range, 2));
		EXPECT_FALSE(State.ClaimOwnership(Range, 0));
		EXPECT_FALSE(State.ClaimOwnership(Range, 2));
		EXPECT_FALSE(State.AcquireOwnership({ERHITextureAspect::Depth, 1, 2, 0, 2}, 0, 2, 1));
		EXPECT_FALSE(State.AcquireOwnership({Aspects, 1, 2, 0, 1}, 0, 2, 1));
		EXPECT_FALSE(State.AcquireOwnership({Aspects, 0, 3, 0, 2}, 0, 2, 1));
		EXPECT_TRUE(State.ClaimOwnership({Aspects, 0, 1, 0, 2}, 1));
		ASSERT_TRUE(State.AcquireOwnership(Range, 0, 2, 1));
		EXPECT_TRUE(State.ClaimOwnership(Range, 2));
		EXPECT_TRUE(State.CanUseOwnership(Range, 2));
		EXPECT_FALSE(State.AcquireOwnership(Range, 0, 2, 1));
	}

	TEST(FVulkanQueueOwnershipTests, RejectedMultiRangeReleaseIsTransactional)
	{
		FVulkanQueueOwnershipTracker State(64);
		ASSERT_TRUE(State.Claim(32, 16, 2));
		const std::array Ranges{FVulkanQueueOwnershipTracker::FRange{0, 16},
			FVulkanQueueOwnershipTracker::FRange{32, 16}};
		EXPECT_FALSE(State.ReleaseRanges(Ranges, 0, 1, 3));
		EXPECT_TRUE(State.Claim(0, 16, 1));
		EXPECT_FALSE(State.IsReleased(32, 16));
		const std::array Overlap{FVulkanQueueOwnershipTracker::FRange{16, 16},
			FVulkanQueueOwnershipTracker::FRange{24, 8}};
		EXPECT_FALSE(State.ReleaseRanges(Overlap, 0, 1, 4));
		EXPECT_TRUE(State.Claim(16, 16, 2));
	}

	TEST(FVulkanResourceTransitionMappingTests, SeparatesGraphicsAndComputeShaderIntent)
	{
		const auto Graphics = MapVulkanResourceState(ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Graphics.StageMask2, vk::PipelineStageFlagBits2::eAllGraphics);
		EXPECT_EQ(Graphics.LegacyStageMask, vk::PipelineStageFlagBits::eAllGraphics);

		const auto Compute = MapVulkanResourceState(ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Compute.StageMask2, vk::PipelineStageFlagBits2::eComputeShader);
		EXPECT_EQ(Compute.LegacyStageMask, vk::PipelineStageFlagBits::eComputeShader);
		EXPECT_TRUE(Compute.AccessMask2 & vk::AccessFlagBits2::eShaderRead);
		EXPECT_TRUE(Compute.AccessMask2 & vk::AccessFlagBits2::eShaderWrite);
		EXPECT_TRUE(Compute.LegacyAccessMask & vk::AccessFlagBits::eShaderRead);
		EXPECT_TRUE(Compute.LegacyAccessMask & vk::AccessFlagBits::eShaderWrite);
	}

	TEST(FVulkanResourceTransitionMappingTests, MapsSync2AndLegacyToEquivalentIntent)
	{
		const std::array States{
			ERHIAccess::VertexBufferRead, ERHIAccess::IndexBufferRead,
			ERHIAccess::GraphicsUniformRead, ERHIAccess::ComputeUniformRead,
			ERHIAccess::GraphicsShaderRead, ERHIAccess::ComputeShaderRead,
			ERHIAccess::TransferRead, ERHIAccess::HostRead,
			ERHIAccess::IndirectArgumentRead,
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::DepthStencilReadWrite,
			ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::ComputeShaderReadWrite,
			ERHIAccess::TransferWrite, ERHIAccess::HostWrite, ERHIAccess::Present};
		for (ERHIAccess State : States)
		{
			const auto Mapping = MapVulkanResourceState(State);
			if (State != ERHIAccess::Present)
			{
				EXPECT_NE(Mapping.StageMask2, vk::PipelineStageFlags2{});
				EXPECT_NE(Mapping.LegacyStageMask, vk::PipelineStageFlags{});
			}
			EXPECT_EQ(Mapping.AccessMask2 == vk::AccessFlags2{},
				Mapping.LegacyAccessMask == vk::AccessFlags{});
		}
		EXPECT_EQ(MapVulkanResourceState(ERHIAccess::TransferRead).Layout,
			vk::ImageLayout::eTransferSrcOptimal);
		EXPECT_EQ(MapVulkanResourceState(ERHIAccess::TransferWrite).Layout,
			vk::ImageLayout::eTransferDstOptimal);
		const auto Indirect = MapVulkanResourceState(
			ERHIAccess::IndirectArgumentRead);
		EXPECT_EQ(Indirect.StageMask2,
			vk::PipelineStageFlagBits2::eDrawIndirect);
		EXPECT_EQ(Indirect.AccessMask2,
			vk::AccessFlagBits2::eIndirectCommandRead);
		EXPECT_EQ(Indirect.LegacyStageMask,
			vk::PipelineStageFlagBits::eDrawIndirect);
		EXPECT_EQ(Indirect.LegacyAccessMask,
			vk::AccessFlagBits::eIndirectCommandRead);
		EXPECT_FALSE(Indirect.bTextureCompatible);
	}

	TEST(FVulkanResourceTransitionMappingTests, ExactBarriersCanBeEncodedInEitherOrderWithoutAResource)
	{
		// Inert handles only. No device, resource wrapper, tracker or submission.
		const vk::Buffer Handle(reinterpret_cast<VkBuffer>(uintptr_t{17}));
		constexpr auto Reads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		auto Encode = [=](ERHIAccess Before, ERHIAccess After) {
			const FVulkanBufferBarrier Input{Handle, 0x100000020ull, 96,
				MapVulkanResourceState(Before), MapVulkanResourceState(After)};
			FVulkanLegacyStages Stages;
			const auto Legacy = Input.EncodeLegacy(Stages);
			return std::tuple{Input.EncodeSync2(), Legacy, Stages.Source, Stages.Destination};
		};
		auto A = [&] { return Encode(ERHIAccess::TransferRead, ERHIAccess::TransferWrite); };
		auto B = [&] { return Encode(ERHIAccess::TransferWrite, Reads); };
		const auto FirstB = B();
		const auto FirstA = A();
		EXPECT_EQ(A(), FirstA);
		EXPECT_EQ(B(), FirstB);
		const auto& [Sync, Legacy, Src, Dst] = FirstB;
		EXPECT_EQ(Sync.srcStageMask, vk::PipelineStageFlagBits2::eTransfer);
		EXPECT_EQ(Sync.dstStageMask, vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader);
		EXPECT_EQ(Sync.srcAccessMask, vk::AccessFlagBits2::eTransferWrite);
		EXPECT_EQ(Sync.dstAccessMask, vk::AccessFlagBits2::eShaderRead);
		EXPECT_EQ(Src, vk::PipelineStageFlagBits::eTransfer);
		EXPECT_EQ(Dst, vk::PipelineStageFlagBits::eAllGraphics | vk::PipelineStageFlagBits::eComputeShader);
		EXPECT_EQ(Legacy.srcAccessMask, vk::AccessFlagBits::eTransferWrite);
		EXPECT_EQ(Legacy.dstAccessMask, vk::AccessFlagBits::eShaderRead);
		auto CheckRange = [&](const auto& Barrier) {
			EXPECT_EQ(Barrier.buffer, Handle);
			EXPECT_EQ(Barrier.offset, 0x100000020ull);
			EXPECT_EQ(Barrier.size, 96u);
			EXPECT_EQ(Barrier.srcQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
			EXPECT_EQ(Barrier.dstQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
		};
		CheckRange(Sync);
		CheckRange(Legacy);

		std::barrier Start(2);
		auto ConcurrentA = std::async(std::launch::async, [&] { Start.arrive_and_wait(); return A(); });
		Start.arrive_and_wait();
		const auto ConcurrentB = B();
		EXPECT_EQ(ConcurrentA.get(), FirstA);
		EXPECT_EQ(ConcurrentB, FirstB);
	}

	TEST(FVulkanResourceTransitionMappingTests, DepthStencilDiscardDropsOnlyTheOldLayout)
	{
		const vk::Image Image(reinterpret_cast<VkImage>(uintptr_t{23}));
		const FVulkanImageBarrier Input{Image, {ERHITextureAspect::Depth | ERHITextureAspect::Stencil, 2, 1, 3, 2},
			MapVulkanResourceState(ERHIAccess::DepthStencilReadWrite), MapVulkanResourceState(SampledDepthRead), true};
		const auto Sync = Input.EncodeSync2();
		FVulkanLegacyStages Stages;
		const auto Legacy = Input.EncodeLegacy(Stages);
		const auto Tests = vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests;
		EXPECT_EQ(Sync.srcStageMask, Tests);
		EXPECT_EQ(Sync.dstStageMask, Tests | vk::PipelineStageFlagBits2::eAllGraphics);
		EXPECT_EQ(Sync.srcAccessMask, vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
		EXPECT_EQ(Sync.dstAccessMask, vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eShaderRead);
		const auto LegacyTests = vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests;
		EXPECT_EQ(Stages.Source, LegacyTests);
		EXPECT_EQ(Stages.Destination, LegacyTests | vk::PipelineStageFlagBits::eAllGraphics);
		EXPECT_EQ(Legacy.srcAccessMask, vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eDepthStencilAttachmentWrite);
		EXPECT_EQ(Legacy.dstAccessMask, vk::AccessFlagBits::eDepthStencilAttachmentRead | vk::AccessFlagBits::eShaderRead);
		auto CheckImage = [&](const auto& Barrier) {
			EXPECT_EQ(Barrier.image, Image);
			EXPECT_EQ(Barrier.oldLayout, vk::ImageLayout::eUndefined);
			EXPECT_EQ(Barrier.newLayout, vk::ImageLayout::eDepthStencilReadOnlyOptimal);
			EXPECT_EQ(Barrier.srcQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
			EXPECT_EQ(Barrier.dstQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
			EXPECT_EQ(Barrier.subresourceRange, vk::ImageSubresourceRange(
				vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil, 2, 1, 3, 2));
		};
		CheckImage(Sync);
		CheckImage(Legacy);
		auto Preserved = Input;
		Preserved.bDiscardContents = false;
		EXPECT_EQ(Preserved.EncodeSync2().oldLayout, vk::ImageLayout::eDepthStencilAttachmentOptimal);
		EXPECT_EQ(Preserved.EncodeLegacy(Stages).oldLayout, vk::ImageLayout::eDepthStencilAttachmentOptimal);
	}

	TEST(FVulkanResourceTransitionTests, DiscardOrdersAllPriorUsesWithoutRangeHistory)
	{
		const auto Source = MapVulkanResourceState(ERHIAccess::Discard);
		const FVulkanImageBarrier Barrier{{}, {ERHITextureAspect::Color, 0, 2, 0, 1}, Source,
			MapVulkanResourceState(ERHIAccess::ColorAttachmentReadWrite), true};
		const auto Sync = Barrier.EncodeSync2();
		EXPECT_EQ(Sync.srcStageMask, vk::PipelineStageFlagBits2::eAllCommands);
		EXPECT_EQ(Sync.srcAccessMask, vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite);
		EXPECT_EQ(Sync.oldLayout, vk::ImageLayout::eUndefined);
		EXPECT_EQ(Sync.newLayout, vk::ImageLayout::eColorAttachmentOptimal);
		FVulkanLegacyStages Stages;
		const auto Legacy = Barrier.EncodeLegacy(Stages);
		EXPECT_EQ(Stages.Source, vk::PipelineStageFlagBits::eAllCommands);
		EXPECT_EQ(Legacy.srcAccessMask, vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
		EXPECT_EQ(Legacy.oldLayout, vk::ImageLayout::eUndefined);
		EXPECT_EQ(Legacy.newLayout, vk::ImageLayout::eColorAttachmentOptimal);
		EXPECT_NE(MapVulkanResourceState(ERHIAccess::None).StageMask2, Sync.srcStageMask);
	}

	TEST(FVulkanResourceTransitionTests, BufferIntervalsSplitAndMergeDeterministically)
	{
		RHIValidation::FBufferState Tracker(64);
		ERHIAccess Tracked = ERHIAccess::Discard;
		EXPECT_TRUE(Tracker.Validate(8, 16, ERHIAccess::None, Tracked));
		Tracker.Apply(8, 16, ERHIAccess::TransferWrite);
		EXPECT_EQ(Tracker.GetIntervals(), (std::vector<RHIValidation::FBufferState::FInterval>{
			{0, 8, ERHIAccess::None}, {8, 16, ERHIAccess::TransferWrite}, {24, 40, ERHIAccess::None}}));
		EXPECT_FALSE(Tracker.Validate(0, 32, ERHIAccess::None, Tracked));
		EXPECT_TRUE(Tracker.Validate(0, 32, ERHIAccess::Discard, Tracked));
		Tracker.Apply(0, 32, ERHIAccess::VertexBufferRead);
		Tracker.Apply(32, 32, ERHIAccess::VertexBufferRead);
		EXPECT_EQ(Tracker.GetIntervals(), (std::vector<RHIValidation::FBufferState::FInterval>{
			{0, 64, ERHIAccess::VertexBufferRead}}));
	}

	TEST(FVulkanResourceTransitionTests, DrawAccessValidationIgnoresUnusedBufferCapacity)
	{
		RHIValidation::FBufferState Tracker(64);
		Tracker.Apply(0, 48, ERHIAccess::IndexBufferRead);

		ERHIAccess Tracked = ERHIAccess::None;
		EXPECT_TRUE(Tracker.Validate(0, 48, ERHIAccess::IndexBufferRead, Tracked));
		EXPECT_EQ(Tracked, ERHIAccess::IndexBufferRead);
		EXPECT_FALSE(Tracker.Validate(0, 64, ERHIAccess::IndexBufferRead, Tracked));
	}

	TEST(FVulkanResourceTransitionTests, TextureStateDoesNotBleedAcrossPlanesMipsOrLayers)
	{
		RHIValidation::FTextureState Tracker(3, 2);
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Depth, 1, 1, 1, 1};
		Tracker.Apply(Range, ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 1, 1), ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Stencil, 1, 1), ERHIAccess::None);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 0, 1), ERHIAccess::None);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 1, 0), ERHIAccess::None);
		ERHIAccess Tracked = ERHIAccess::Discard;
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::DepthStencilReadWrite, Tracked));
		EXPECT_FALSE(Tracker.Validate({ERHITextureAspect::Depth, 0, 2, 1, 1},
			ERHIAccess::None, Tracked));
	}

	TEST(FVulkanResourceTransitionTests,
		DualUseTextureDescriptorLayoutFollowsBindingAndExactTrackedRange)
	{
		RHIValidation::FTextureState Tracker(2, 2);
		const FRHITextureSubresourceRange Range{
			ERHITextureAspect::Color, 1, 1, 1, 1};
		ERHIAccess Tracked = ERHIAccess::None;

		Tracker.Apply(Range, ERHIAccess::GraphicsShaderReadWrite);
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderReadWrite, Tracked));
		EXPECT_FALSE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_EQ(GetVulkanDescriptorImageLayout(ERHIBindingType::StorageImage),
			vk::ImageLayout::eGeneral);

		Tracker.Apply(Range, ERHIAccess::GraphicsShaderRead);
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Tracker.Validate({ERHITextureAspect::Color, 0, 2, 1, 1}, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_EQ(GetVulkanDescriptorImageLayout(ERHIBindingType::Texture),
			vk::ImageLayout::eShaderReadOnlyOptimal);
	}

	TEST(FVulkanResourceTransitionTests, MergedReadsSatisfyBindingsButTransitionsRequireExactSource)
	{
		const auto Graphics = ERHIAccess::GraphicsShaderRead;
		const auto Compute = ERHIAccess::ComputeShaderRead;
		const auto Vertex = ERHIAccess::VertexBufferRead;
		ERHIAccess Tracked = ERHIAccess::None;
		RHIValidation::FTextureState Texture(2, 1);
		const FRHITextureSubresourceRange Both{ERHITextureAspect::Color, 0, 2, 0, 1};
		const FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 1, 0, 1};
		Texture.Apply(Both, Graphics);
		Texture.Apply(First, Graphics | Compute);
		EXPECT_TRUE(Texture.Validate(Both, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(First, ERHIAccess::GraphicsShaderReadWrite, Tracked));
		EXPECT_TRUE(Texture.Validate(First, Compute, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(Both, Compute, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(First, Graphics, Tracked));
		EXPECT_TRUE(Texture.Validate(First, Graphics | Compute, Tracked));

		const FRHITextureSubresourceRange Depth{ERHITextureAspect::Depth, 0, 1, 0, 1};
		Texture.Apply(Depth, SampledDepthRead);
		EXPECT_TRUE(Texture.Validate(Depth, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_TRUE(Texture.Validate(Depth, ERHIAccess::DepthStencilRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(Depth, Graphics, Tracked));
		const auto State = MapVulkanResourceState(SampledDepthRead);
		EXPECT_EQ(State.Layout, vk::ImageLayout::eDepthStencilReadOnlyOptimal);
		EXPECT_TRUE(bool(State.AccessMask2 & vk::AccessFlagBits2::eDepthStencilAttachmentRead));
		EXPECT_TRUE(bool(State.AccessMask2 & vk::AccessFlagBits2::eShaderRead));

		RHIValidation::FBufferState Buffer(64);
		Buffer.Apply(0, 32, Vertex | Graphics);
		Buffer.Apply(32, 32, Vertex);
		EXPECT_TRUE(Buffer.Validate(0, 64, Vertex, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Buffer.Validate(0, 64, Graphics, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Buffer.Validate(0, 32, Vertex, Tracked));
		EXPECT_TRUE(Buffer.Validate(0, 32, Vertex | Graphics, Tracked));
	}

	TEST(FVulkanResourceTransitionTests, GraphicsPrimariesEncodeInterleavedBarriersAndCopiesInEitherOrder)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				constexpr auto Write = ERHIAccess::TransferWrite;
				constexpr auto Read = ERHIAccess::TransferRead;
				constexpr auto Sample = ERHIAccess::GraphicsShaderRead;
				constexpr auto Discard = ERHIAccess::Discard;
				for (auto Order : {EPrimaryOrder::BFirst, EPrimaryOrder::AFirst, EPrimaryOrder::Combined, EPrimaryOrder::Serial})
				{
					SCOPED_TRACE(Mode);
					SCOPED_TRACE(int(Order));
					auto MakeBuffer = [](const char* Name) {
						return RHICreateBuffer(FRHIBufferCreateDesc::Create(Name, 32, 4,
							EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
					};
					auto Source = MakeBuffer("ParallelSource");
					auto Middle = MakeBuffer("ParallelMiddle");
					auto Output = MakeBuffer("ParallelOutput");
					auto Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D("ParallelTarget", 4, 1,
						EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy |
							ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(Source && Middle && Output && Texture);
					const std::array<uint32, 4> Expected{0x01234567, 0x89abcdef, 0x76543210, 0xfedcba98};
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					Commands.WriteBuffer(Source, 8, std::as_bytes(std::span{Expected}));
					Commands.Transition(std::array{FRHITransitionInfo::Whole(Middle, Discard, Write),
						FRHITransitionInfo::Whole(Output, Discard, Write), FRHITransitionInfo::Whole(Texture, Discard, Write)});
					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();

					FRHICommandList A, B;
					A.SwitchPipeline(ERHIPipeline::Graphics);
					A.TransitionInternal(std::array{FRHITransitionInfo{Source, 8, 16, Write, Read},
						FRHITransitionInfo::Whole(Texture, Write, Sample)});
					A.CopyBuffer(Source, Middle, std::array{FRHIBufferCopyRegion{8, 12, 16}});
					A.TransitionInternal(std::array{FRHITransitionInfo{Source, 8, 16, Read, Write}});
					A.FinishRecording();
					B.SwitchPipeline(ERHIPipeline::Graphics);
					B.TransitionInternal(std::array{FRHITransitionInfo{Middle, 12, 16, Write, Read},
						FRHITransitionInfo::Whole(Texture, Sample, Write)});
					B.CopyBuffer(Middle, Output, std::array{FRHIBufferCopyRegion{12, 4, 16}});
					B.TransitionInternal(std::array{FRHITransitionInfo{Output, 4, 16, Write, Read}});
					B.FinishRecording();

					SubmitPrimaryPair(std::move(A), std::move(B), Order);
					EXPECT_EQ(Output->GetTrackedAccess().Access, Write);
					Commands.CopyBufferToTexture(Output, Texture, std::array{FRHIBufferTextureCopyRegion{
						.BufferOffset = 4, .TextureExtent = {4, 1, 1}}});
					Commands.Transition(std::array{FRHITransitionInfo::Whole(Texture, Write, Sample)});
					FByteBuffer Actual;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
					const auto Bytes = std::as_bytes(std::span{Expected});
					EXPECT_EQ(Actual, FByteBuffer(Bytes.begin(), Bytes.end()));
				}
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, FailedInlinePrefixDiscardsFinalizedBarrierBeforeFirstClaim)
	{
		FScopedVulkanTestDevice Scope;
		ASSERT_TRUE(Scope.Initialize("inline"));
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("CanceledBarrier", 32, 4,
				EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
			ASSERT_TRUE(Buffer);
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			std::binary_semaphore Finalized(0);
			FRHIRenderPassTranslationProbe Probe;
			Probe.OnPrimaryFinalized = [&](size_t) { Finalized.release(); };
			SetRenderPassTranslationProbe(&Probe);
			Commands.EnqueueLambda([&] {
				EXPECT_TRUE(Finalized.try_acquire_for(std::chrono::seconds(10)));
				throw std::runtime_error("failed before barrier handoff");
			});
			FRHICommandList Suffix;
			Suffix.SwitchPipeline(ERHIPipeline::Graphics);
			Suffix.TransitionInternal(std::array{FRHITransitionInfo{Buffer, 8, 16,
				ERHIAccess::TransferWrite, ERHIAccess::TransferRead}});
			Suffix.FinishRecording();
			Commands.QueueCommandList(std::move(Suffix));
			EXPECT_THROW(Commands.GetExecutor().Submit(ERHISubmitFlags::SubmitToGPU), std::runtime_error);
			SetRenderPassTranslationProbe(nullptr);
			auto& Owner = FVulkanBuffer::Cast(Buffer.GetReference())->GetStateTracker();
			EXPECT_TRUE(Owner.CanUse(8, 16, 0));
			EXPECT_TRUE(Owner.CanUse(8, 16, 1));
			EXPECT_EQ(Buffer->GetTrackedAccess().Access, ERHIAccess::None);
			if (RHIValidation::IsEnabled())
			{
				ERHIAccess Actual{};
				EXPECT_TRUE(Buffer->GetValidationState().Validate(8, 16, ERHIAccess::None, Actual));
			}
		});
	}

	TEST(FVulkanResourceTransitionTests, UnresolvedBarrierKeepsEntireGraphicsListOrdered)
	{
		FScopedVulkanTestDevice Scope;
		ASSERT_TRUE(Scope.Initialize("threaded"));
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("OrderedBarrier", 32, 4,
				EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
			ASSERT_TRUE(Buffer);
			constexpr auto Write = ERHIAccess::TransferWrite;
			constexpr auto Read = ERHIAccess::TransferRead;
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.Transition(std::array{FRHITransitionInfo::Whole(Buffer, ERHIAccess::Discard, Write)});
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			FRHICommandList List;
			List.SwitchPipeline(ERHIPipeline::Graphics);
			List.TransitionInternal(std::array{FRHITransitionInfo{Buffer, 0, 16, Write, Read}});
			List.TransitionInternal(std::array{FRHITransitionInfo{Buffer, 0, 16, Read, ERHIAccess::Tracked}});
			List.FinishRecording();
			std::atomic<int> Primaries = 0;
			FRHIRenderPassTranslationProbe Probe;
			Probe.OnPrimary = [&](size_t) { ++Primaries; };
			SetRenderPassTranslationProbe(&Probe);
			Commands.QueueCommandList(std::move(List));
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			SetRenderPassTranslationProbe(nullptr);
			EXPECT_EQ(Primaries.load(), 0);
		});
	}

	TEST(FVulkanResourceTransitionTests, InternalBarriersValidateWithoutPublishingPartialAccess)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("Handoff", 64, 4,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy));
				ASSERT_TRUE(Buffer);
				constexpr auto Write = ERHIAccess::TransferWrite;
				constexpr auto Read = ERHIAccess::VertexBufferRead;
				Commands.Transition(std::array{FRHITransitionInfo::Whole(Buffer, ERHIAccess::Discard, Write)});
				const std::array Transition{FRHITransitionInfo{Buffer, 0, 16, Write, Read}};
				Commands.TransitionInternal(Transition);
				Commands.EnqueueLambda([&] {
					auto* Bytes = FVulkanBuffer::Cast(Buffer.GetReference());
					EXPECT_EQ(Buffer->GetTrackedAccess().Access, Write);
					EXPECT_EQ(Buffer->GetTrackedAccess().Pipelines, ERHIPipeline::Graphics);
					FDynamicRHI::FRHIFinalizeContextsArgs Uses;
					Uses.Graphics = GDynamicRHI->RHIGetCommandContext(ERHIPipeline::Graphics);
					static_cast<FVulkanCommandListContext&>(*Uses.Graphics).AssertAccess(Bytes, 0, 16, Read);
					auto Checks = GDynamicRHI->RHIFinalizeContexts(std::move(Uses));
					ASSERT_EQ(bool(Checks.Graphics), RHIValidation::IsEnabled());
					if (Checks.Graphics)
					{
						ASSERT_FALSE(Checks.Graphics->Validation.empty());
						const RHIValidation::FOperation WrongRange{RHIValidation::FBufferUse{
							TRefCountPtr<const FRHIBuffer>(Bytes), 16, 16, Read, RHIValidation::EAccessCheck::Binding},
							ERHIPipeline::Graphics};
						EXPECT_FALSE(WrongRange.Validate());
						GDynamicRHI->RHIGetDefaultContext()->RHIGetCommandSubmission().Enqueue(std::move(Checks.Graphics));
					}
					EXPECT_EQ(Buffer->GetTrackedAccess().Access, Write);
				});
				Commands.TransitionInternal(std::array{FRHITransitionInfo{Buffer, 0, 16, Read, Write}});
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("FirstUse", 64, 4, EBufferUsageFlags::VertexBuffer));
				auto Image = RHICreateTexture(FRHITextureCreateDesc::Create2D("FirstUseImage", 8, 8,
					EPixelFormat::RGBA8_UNORM).SetNumMips(3).SetFlags(ETextureCreateFlags::ShaderResource));
				auto Target = RHICreateTexture(FRHITextureCreateDesc::Create2D("ParentTarget", 8, 8,
					EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
				ASSERT_TRUE(Buffer && Image && Target);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.Transition(std::array{FRHITransitionInfo::Whole(Target,
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite)});
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				std::array<std::weak_ptr<int>, 3> Leases;
				Commands.EnqueueLambda([&] {
					auto* Parent = GDynamicRHI->RHIGetDefaultContext();
					const auto Family = static_cast<FVulkanCommandListContext*>(Parent)->GetQueue()->GetFamilyIndex();
					const auto Other = Family + 1;
					auto* Bytes = FVulkanBuffer::Cast(Buffer.GetReference());
					auto* Texture = static_cast<FVulkanTexture*>(Image.GetReference());
					auto Range = [](uint32 Index) {
						return FRHITextureSubresourceRange{ERHITextureAspect::Color, Index, 1, 0, 1};
					};
					// Seed only logical state. No transition has claimed either physical resource.
					auto Record = [&](uint32 Index, FRHIParallelRenderPassState* Pass) {
						FDynamicRHI::FRHIFinalizeContextsArgs Args;
						Args.bRenderPassChild = Pass != nullptr;
						Args.Graphics = Pass ? GDynamicRHI->RHIGetParallelCommandContext(*Pass)
							: GDynamicRHI->RHIGetCommandContext(ERHIPipeline::Graphics);
						auto& Context = static_cast<FVulkanCommandListContext&>(*Args.Graphics);
						const uint32 Offset = Index * 16;
						if (RHIValidation::IsEnabled())
						{
							Bytes->GetValidationState().Apply(Offset, 16, ERHIAccess::VertexBufferRead);
							Texture->GetValidationState().Apply(Range(Index), ERHIAccess::GraphicsShaderRead);
						}
						auto Lease = std::make_shared<int>(Index);
						Leases[Index] = Lease;
						Args.Graphics->RHISetReplayStorageOwner(Lease);
						Args.Graphics->RHIBindVertexBuffer(0, Buffer, Offset);
						Context.AssertAccess(Bytes, Offset, 16, ERHIAccess::VertexBufferRead);
						Context.AssertAccess(Texture, Range(Index), ERHIAccess::GraphicsShaderRead);
						Args.Graphics->RHISetReplayStorageOwner({});
						return GDynamicRHI->RHIFinalizeContexts(std::move(Args));
					};
					auto Check = [&](uint32 Index, bool Claimed) {
						EXPECT_EQ(Bytes->GetStateTracker().CanUse(Index * 16, 16, Other), !Claimed);
						EXPECT_EQ(Texture->GetStateTracker().CanUseOwnership(Range(Index), Other), !Claimed);
						EXPECT_EQ(Buffer->GetTrackedAccess().Access, ERHIAccess::None);
						EXPECT_EQ(Image->GetTrackedAccess().Access, ERHIAccess::None);
					};
					auto Primary = Record(0, nullptr);
					Check(0, false);
					Parent->RHIGetCommandSubmission().Enqueue(std::move(Primary.Graphics));
					Check(0, true);
					FRHIRenderPassInfo Info;
					Info.RenderTargetLayout.NumColorRenderTargets = 1;
					auto& Attachment = Info.RenderTargetLayout.ColorAttachments[0].RenderTarget;
					Attachment.Format = EPixelFormat::RGBA8_UNORM;
					Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
					Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
					Info.ColorRenderTargets[0] = Target;
					auto Pass = Parent->RHIBeginParallelRenderPass(Info, "OrderedUses");
					Record(1, Pass.get()).RenderPassChild.reset();
					EXPECT_TRUE(Leases[1].expired());
					Check(1, false);
					// Finish the second child first, consume in the parent's declared order.
					auto Second = Record(2, Pass.get());
					auto First = Record(1, Pass.get());
					Check(1, false);
					Check(2, false);
					std::array Children{std::move(First.RenderPassChild), std::move(Second.RenderPassChild)};
					Parent->RHIEndParallelRenderPass(*Pass, Children);
					Check(1, true);
					Check(2, true);
					EXPECT_TRUE(Bytes->GetStateTracker().CanUse(48, 16, Other));
					for (const auto& Lease : Leases) EXPECT_FALSE(Lease.expired());
				});
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				Commands.GetExecutor().ExecuteSynchronousOperation(false, [] { WaitForAllVulkanSubmissionsForTesting(); });
				for (const auto& Lease : Leases) EXPECT_TRUE(Lease.expired());
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, RejectedTailPreservesAccessAndOwnership)
	{
		FScopedVulkanTestDevice Scope;
		ASSERT_TRUE(Scope.Initialize("inline"));
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			// Isolate the ordered batch from the driver. These resources never reach a GPU command.
			auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("BatchBuffer", 64, 4,
				EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::ShaderResource));
			auto Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D(
				"BatchTexture", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Buffer && Texture);
			auto& Bytes = Buffer->GetValidationState();
			auto& Image = Texture->GetValidationState();
			auto& Ownership = static_cast<FVulkanTexture*>(Texture.GetReference())->GetStateTracker();
			constexpr auto Reads = ERHIAccess::VertexBufferRead | ERHIAccess::GraphicsShaderRead;
			constexpr auto Write = ERHIAccess::TransferWrite;
			constexpr FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 1, 0, 1};
			constexpr FRHITextureSubresourceRange Last{ERHITextureAspect::Color, 1, 1, 0, 1};
			Bytes.Apply(0, 32, Reads);
			Bytes.Apply(32, 32, Write);
			Image.Apply(First, Write);
			Image.Apply(Last, Write);
			const auto Prefix = Bytes.GetIntervals();
			std::array Infos{
				FRHITransitionInfo{Buffer, 0, 16, Reads, Write},
				FRHITransitionInfo{Buffer, 32, 16, ERHIAccess::VertexBufferRead, Reads},
				FRHITransitionInfo{Texture, First, Write, ERHIAccess::GraphicsShaderRead, true},
				FRHITransitionInfo{Texture, Last, ERHIAccess::GraphicsShaderRead, Write}};
			const FVulkanTransitionBatch Batch{Infos};
			auto CheckPrefix = [&] {
				EXPECT_EQ(Bytes.GetIntervals(), Prefix);
				EXPECT_TRUE(FVulkanBuffer::Cast(Buffer.GetReference())->GetStateTracker().CanUse(0, 64, 1));
				EXPECT_TRUE(Ownership.CanUseOwnership(First, 1));
				EXPECT_EQ(Image.Get(ERHITextureAspect::Color, 0, 0), Write);
				EXPECT_EQ(Image.Get(ERHITextureAspect::Color, 1, 0), Write);
			};
			if (RHIValidation::IsEnabled())
			{
				auto Result = Batch.Validate(0);
				ASSERT_FALSE(Result);
				EXPECT_NE(Result.error().find("offset=32"), std::string::npos);
				CheckPrefix();
			}
			Infos[1].ExpectedBefore = Write;
			if (RHIValidation::IsEnabled())
			{
				auto Result = Batch.Validate(0);
				ASSERT_FALSE(Result);
				EXPECT_NE(Result.error().find("mip=1+1"), std::string::npos);
				CheckPrefix();
			}
			Infos.back().ExpectedBefore = ERHIAccess::Discard;
			ASSERT_TRUE(Ownership.ClaimOwnership(Last, 0));
			ASSERT_TRUE(Ownership.ReleaseOwnership(Last, 0, 1, 42));
			EXPECT_FALSE(Batch.Validate(0));
			FVulkanRecordedAccess Chain;
			Chain.Barriers.push_back({{}, {Infos[0]}});
			Chain.Barriers.push_back({{}, {Infos.back()}});
			EXPECT_FALSE(Chain.ValidateOwnership(0));
			CheckPrefix();
			Chain.Barriers.pop_back();
			Chain.Images.push_back({&Ownership, Last});
			EXPECT_FALSE(Chain.ValidateOwnership(0));
			Chain.Images.back().Range = First;
			EXPECT_TRUE(Chain.ValidateOwnership(0));
			auto* NativeBuffer = FVulkanBuffer::Cast(Buffer.GetReference());
			auto& BufferOwner = NativeBuffer->GetStateTracker();
			ASSERT_TRUE(BufferOwner.Claim(48, 16, 0));
			ASSERT_TRUE(BufferOwner.Release(48, 16, 0, 1, 44));
			Chain.Buffers.push_back({&BufferOwner, 48, 16});
			EXPECT_FALSE(Chain.ValidateOwnership(0));
			EXPECT_TRUE(BufferOwner.CanUse(0, 16, 1));
			ASSERT_TRUE(BufferOwner.Acquire(48, 16, 0, 1, 44));
			ASSERT_TRUE(BufferOwner.Release(48, 16, 1, 0, 45));
			ASSERT_TRUE(BufferOwner.Acquire(48, 16, 1, 0, 45));
			EXPECT_TRUE(Chain.ValidateOwnership(0));
			ASSERT_TRUE(Ownership.AcquireOwnership(Last, 0, 1, 42));
			ASSERT_TRUE(Ownership.ReleaseOwnership(Last, 1, 0, 43));
			ASSERT_TRUE(Ownership.AcquireOwnership(Last, 1, 0, 43));
			ASSERT_TRUE(Batch.Validate(0));
			Batch.CommitBarrier(0);
			for (const auto& Info : Infos) RHIValidation::Commit(Info, ERHIPipeline::Graphics);
			EXPECT_EQ(Buffer->GetTrackedAccess().Access, ERHIAccess::None);
			EXPECT_FALSE(FVulkanBuffer::Cast(Buffer.GetReference())->GetStateTracker().CanUse(0, 16, 1));
			EXPECT_TRUE(FVulkanBuffer::Cast(Buffer.GetReference())->GetStateTracker().CanUse(16, 16, 1));
			EXPECT_FALSE(Ownership.CanUseOwnership(First, 1));
			EXPECT_EQ(Texture->GetTrackedAccess().Access, ERHIAccess::None);
			if (RHIValidation::IsEnabled()) EXPECT_FALSE(Batch.Validate(0));
		});
	}

	TEST(FVulkanResourceTransitionTests, UploadBetweenTransitionsUpdatesOnlyThePatchedInterval)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode)) << Mode;
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("OrderedUpload", 64, 4,
					EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::SourceCopy));
				ASSERT_TRUE(Buffer);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				constexpr auto Vertex = ERHIAccess::VertexBufferRead;
				constexpr auto Write = ERHIAccess::TransferWrite;
				Commands.Transition(std::array{FRHITransitionInfo::Whole(Buffer, ERHIAccess::Discard, Vertex)});
				Commands.BindVertexBuffer(0, Buffer, 0);
				const std::array<std::byte, 16> Patch{std::byte{19}};
				Commands.WriteBuffer(Buffer, 16, Patch);
				const std::array Patched{
					FRHITransitionInfo{Buffer, 16, 16, Write, Vertex},
					FRHITransitionInfo{Buffer, 32, 32, Vertex, ERHIAccess::TransferRead}};
				Commands.TransitionInternal(Patched);
				Commands.BindVertexBuffer(0, nullptr, 0);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(Buffer->GetTrackedAccess().Access, Vertex);
				if (!RHIValidation::IsEnabled()) return;
				const auto& Tracker = Buffer->GetValidationState();
				EXPECT_EQ(Tracker.GetIntervals(), (std::vector<RHIValidation::FBufferState::FInterval>{
					{0, 32, Vertex}, {32, 32, ERHIAccess::TransferRead}}));
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, GraphAttachmentBoundariesReplayExactViewsInlineAndThreaded)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode)) << Mode;
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				FTextureRHIRef Color = RHICreateTexture(FRHITextureCreateDesc::Create2D(
					"GraphAttachmentColor", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				FTextureRHIRef Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D(
					"GraphAttachmentDepth", 8, 8, EPixelFormat::D32).SetNumMips(2)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Color && Depth);
				for (uint32 Reuse = 0; Reuse < 2; ++Reuse)
				{
					FRDGBuilder Graph;
					const auto Initial = Reuse ? ERHIAccess::GraphicsShaderRead : ERHIAccess::Discard;
					const auto ColorHandle = Graph.RegisterExternalTexture(Color, "Color", Initial, ERHIAccess::GraphicsShaderRead);
					const auto DepthHandle = Graph.RegisterExternalTexture(Depth, "Depth", Initial, ERHIAccess::GraphicsShaderRead);
					for (const auto Load : {ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetLoadAction::Load})
					{
						auto Parameters = Graph.AllocParameters<FRenderTargetBindingSlots>();
						Parameters->Output[0] = {ColorHandle, {ERHITextureAspect::Color, 1, 1, 0, 1}, Load};
						Parameters->DepthStencil = {DepthHandle, {ERHITextureAspect::Depth, 1, 1, 0, 1}, Load};
						FRDGRasterPassOptions Options;
						Options.ColorClearValues[0] = FClearValueBinding(Reuse == 0 ? 1.0f : 0.0f,
							Reuse == 0 ? 0.0f : 1.0f, 0.0f, 1.0f);
						Options.DepthStencilClearValue = FClearValueBinding(0.25f, 0u);
						Graph.AddRasterPass(Load == ERHIRenderTargetLoadAction::Clear ? "Clear" : "Load",
							Parameters, [](FRHICommandListImmediate& List,
								const FRenderTargetBindingSlots&) {
								EXPECT_TRUE(List.IsInsideRenderPass());
							}, Options);
					}
					auto Parameters = Graph.AllocParameters<FGraphSampleBoundaryParameters>();
					Parameters->Inputs[0] = {ColorHandle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
					Parameters->Inputs[1] = {DepthHandle, {ERHITextureAspect::Depth, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
					Graph.AddPass("Sample", ERDGPassType::Graphics, Parameters,
						[](FRHICommandListImmediate&, const FGraphSampleBoundaryParameters& Values) {
							EXPECT_NE(Values.Inputs[0].Texture->GetRHI(), nullptr);
							EXPECT_NE(Values.Inputs[1].Texture->GetRHI(), nullptr);
						});
					Graph.Execute(Commands);

					EXPECT_FALSE(Graph.GetPasses()[0].bRasterEnd);
					EXPECT_FALSE(Graph.GetPasses()[1].bRasterBegin);
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
					EXPECT_EQ(Color->GetTrackedAccess().Access, ERHIAccess::GraphicsShaderRead);
					EXPECT_EQ(Depth->GetTrackedAccess().Access, ERHIAccess::GraphicsShaderRead);
					EXPECT_EQ(Color->GetTrackedAccess().Pipelines, ERHIPipeline::Graphics);
					FByteBuffer Bytes;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Color, 1, 0, Bytes));
					ASSERT_EQ(Bytes.size(), 4u * 4u * 4u);
					for (size_t Index = 0; Index < Bytes.size(); Index += 4)
					{
						EXPECT_EQ(Bytes[Index], Reuse == 0 ? std::byte{255} : std::byte{0});
						EXPECT_EQ(Bytes[Index + 1], Reuse == 0 ? std::byte{0} : std::byte{255});
						EXPECT_EQ(Bytes[Index + 2], std::byte{0});
						EXPECT_EQ(Bytes[Index + 3], std::byte{255});
					}
				}
				FRHIDiagnosticSnapshot Diagnostics;
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					Diagnostics = GDynamicRHI->RHIGetDiagnosticSnapshot();
				});
				EXPECT_EQ(Diagnostics.Messages.Error, 0u) << Mode;
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, HardwareRecordsBufferAndDisjointTextureTransitions)
	{
		FScopedVulkanTestDevice Scope;

		ASSERT_TRUE(Scope.Initialize("inline"));
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create(
				"TransitionHardwareBuffer", 64, 4,
				EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer));
			FBufferRHIRef BurstBuffer = RHICreateBuffer(FRHIBufferCreateDesc::Create(
				"TransitionBurstBuffer", 64, 1,
				EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer));
			FTextureRHIRef Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D(
				"TransitionHardwareTexture", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Buffer && BurstBuffer && Texture);

			const std::array BufferWriteTransitions{FRHITransitionInfo::Whole(
				Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::TransferWrite)};
			const std::array BufferReadTransitions{FRHITransitionInfo::Whole(
				Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead)};
			const std::array TextureWriteTransitions{
				FRHITransitionInfo{Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::Discard, ERHIAccess::TransferWrite}};
			const std::array TextureReadTransitions{
				FRHITransitionInfo{Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}};
			Commands.Transition(BufferWriteTransitions);
			Commands.TransitionInternal(TextureWriteTransitions);
			Commands.Transition(BufferReadTransitions);
			Commands.TransitionInternal(TextureReadTransitions);
			std::vector<FRHITransitionInfo> BurstWriteTransitions;
			std::vector<FRHITransitionInfo> BurstReadTransitions;
			for (uint64 Offset = 0; Offset < 64; ++Offset)
			{
				BurstWriteTransitions.push_back({BurstBuffer.GetReference(), Offset, 1,
					ERHIAccess::Discard, ERHIAccess::TransferWrite});
				BurstReadTransitions.push_back({BurstBuffer.GetReference(), Offset, 1,
					ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			}
			Commands.TransitionInternal(BurstWriteTransitions);
			Commands.TransitionInternal(BurstReadTransitions);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			if (GDynamicRHI->RHIGetCapabilities()->bSupportsSynchronization2)
			{
				Commands.Transition(std::array{FRHITransitionInfo::Whole(
					Buffer.GetReference(), ERHIAccess::VertexBufferRead,
					ERHIAccess::TransferWrite)});
				Commands.Transition(std::array{FRHITransitionInfo::Whole(
					Buffer.GetReference(), ERHIAccess::TransferWrite,
					ERHIAccess::VertexBufferRead)});
				Commands.TransitionInternal(std::array{FRHITransitionInfo{
					Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferWrite}});
				Commands.TransitionInternal(std::array{FRHITransitionInfo{
					Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
				for (FRHITransitionInfo& Transition : BurstWriteTransitions)
					Transition.ExpectedBefore = ERHIAccess::VertexBufferRead;
				Commands.TransitionInternal(BurstWriteTransitions);
				Commands.TransitionInternal(BurstReadTransitions);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
			}

			auto* VulkanBuffer = static_cast<FVulkanBuffer*>(Buffer.GetReference());
			auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture.GetReference());
			EXPECT_EQ(VulkanBuffer->GetTrackedAccess().Access, ERHIAccess::VertexBufferRead);
			EXPECT_EQ(VulkanTexture->GetTrackedAccess().Access, ERHIAccess::None);
			if (RHIValidation::IsEnabled())
			{
				EXPECT_EQ(VulkanTexture->GetValidationState().Get(ERHITextureAspect::Color, 1, 0), ERHIAccess::GraphicsShaderRead);
				EXPECT_EQ(VulkanTexture->GetValidationState().Get(ERHITextureAspect::Color, 0, 0), ERHIAccess::None);
			}

			Buffer = nullptr;
			BurstBuffer = nullptr;
			Texture = nullptr;
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}



	TEST(FVulkanResourceTransitionTests, TransientBufferAliasingOwnsDistinctHandlesAndPreservesCopiedBytes)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode)) << Mode;
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Desc = FRHIBufferCreateDesc::Create("AliasedBuffer", 64, 4,
					EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy);
				Desc.Aliasing = ERHITransientAliasing::Enabled;
				auto Root = GDynamicRHI->RHICreateBuffer(Commands, Desc);
				ASSERT_TRUE(Root);
				auto Alias = GDynamicRHI->RHICreateAliasedBuffer(Desc, Root);
				ASSERT_TRUE(Alias);
				auto* A = FVulkanBuffer::Cast(Root.GetReference());
				auto* B = FVulkanBuffer::Cast(Alias.GetReference());
				EXPECT_NE(A->GetHandle(), B->GetHandle());
				EXPECT_TRUE(A->SharesBackingAllocationWith(*B));
				auto Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D("AliasReadback", 4, 4, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Texture);
				for (uint32 Reuse = 0; Reuse != 2; ++Reuse)
				{
					const FByteBuffer Initial(64, std::byte{17});
					const FByteBuffer Expected(64, Reuse == 0 ? std::byte{91} : std::byte{173});
					Commands.AliasingBarrier({nullptr, Root});
					Commands.WriteBuffer(Root, 0, Initial);
					Commands.AliasingBarrier({Root, Alias});
					Commands.WriteBuffer(Alias, 0, Expected);
					Commands.Transition(std::array{FRHITransitionInfo{Alias, 0, 64, ERHIAccess::TransferWrite, ERHIAccess::TransferRead}});
					Commands.Transition(std::array{FRHITransitionInfo{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
					Commands.CopyBufferToTexture(Alias, Texture, std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {4, 4, 1}}});
					FByteBuffer Actual;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
					EXPECT_EQ(Actual, Expected);
				}
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, TransientImageAliasingPreservesPixelsAcrossGraphs)
	{
		class FAllocator final : public FRDGResourceAllocator
		{
		public:
			FTextureRHIRef Root;
			std::map<uint32, FTextureRHIRef> Textures;
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
				static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
				Desc.Aliasing = ERHITransientAliasing::Enabled;
				if (Source) Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Source->Texture);
				else
				{
					if (!Root) Root = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
					Backing.Texture = Root;
				}
				Textures[Request.ResourceId] = Backing.Texture;
				Backing.PhysicalAllocationId = 1;
				Backing.bAliasRoot = !Source && Request.bHasAliasSuccessor;
				Backing.AliasSourceId = Request.AliasSourceId;
				Backing.AllocationDisposition = "fixture";
			}
		};
		for (const char* Mode : {"inline", "threaded"})
		{
			FScopedVulkanTestDevice Scope;
			ASSERT_TRUE(Scope.Initialize(Mode)) << Mode;
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				FAllocator Allocator;
				auto Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D("AliasDepth", 8, 8, EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
				ASSERT_TRUE(Depth);
				for (uint32 Reuse = 0; Reuse != 2; ++Reuse)
				{
					FRDGBuilder Graph;
					Graph.Configure({.bEnableTransientAliasing = true});
					const auto DepthHandle = Graph.RegisterExternalTexture(Depth, "Depth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
					for (uint32 Index = 0; Index != 3; ++Index)
					{
						const auto Color = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("AliasColor", 8, 8, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback)}, std::format("Color{}", Index));
						auto Parameters = Graph.AllocParameters<FRenderTargetBindingSlots>();
						Parameters->Output[0] = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
						Parameters->DepthStencil = {DepthHandle, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
						FRDGRasterPassOptions Options;
						Options.ColorClearValues[0] = FClearValueBinding(Reuse == 0 ? 1.0f : 0.0f, Reuse == 0 ? 0.0f : 1.0f, Index / 2.0f, 1.0f);
						Graph.AddRasterPass(std::format("Clear{}", Index), Parameters,
							[](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {}, Options);
					}
					Graph.Execute(Commands, &Allocator);

					ASSERT_EQ(Graph.GetExecutionPlan().AliasingHandoffs.size(), 2u);
					ASSERT_EQ(Allocator.Textures.size(), 3u);
					auto* Root = static_cast<FVulkanTexture*>(Allocator.Root.GetReference());
					for (const auto& [Id, Texture] : Allocator.Textures)
					{
						const auto* Alias = static_cast<FVulkanTexture*>(Texture.GetReference());
						EXPECT_TRUE(Alias->SharesBackingAllocationWith(*Root));
						if (Alias != Root) EXPECT_NE(Alias->Image, Root->Image);
					}
					FByteBuffer Bytes;
					auto* Last = Allocator.Textures.rbegin()->second.GetReference();
					Commands.Transition(std::array{FRHITransitionInfo::Whole(Last, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::TransferRead)});
					ASSERT_TRUE(Commands.ReadTexture2D(Last, 0, 0, Bytes));
					ASSERT_EQ(Bytes.size(), 8u * 8u * 4u);
					for (size_t Index = 0; Index < Bytes.size(); Index += 4)
					{
						EXPECT_EQ(Bytes[Index], Reuse == 0 ? std::byte{255} : std::byte{0});
						EXPECT_EQ(Bytes[Index + 1], Reuse == 0 ? std::byte{0} : std::byte{255});
						EXPECT_EQ(Bytes[Index + 2], std::byte{255});
						EXPECT_EQ(Bytes[Index + 3], std::byte{255});
					}
				}
			});
		}
	}

	TEST(FVulkanResourceTransitionTests, RenderGraphTransitionsReplayThroughVulkanStateTracking)
	{
		FScopedVulkanTestDevice Scope;
		ASSERT_TRUE(Scope.Initialize("inline"));
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create(
				"GraphBuffer", 64, 4, EBufferUsageFlags::Static
					| EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy));
			const auto TextureDesc = FRHITextureCreateDesc::Create2D(
				"GraphTexture", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetNumMips(2).SetFlags(ETextureCreateFlags::DestinationCopy
					| ETextureCreateFlags::ShaderResource);
			FTextureRHIRef Texture = RHICreateTexture(TextureDesc);
			ASSERT_TRUE(Buffer && Texture);
			bool bExecuted = false;
			{
				FRDGBuilder Builder;
				const auto GraphBuffer = Builder.CreateBuffer(
					FRDGBufferDesc{.Buffer = Buffer->GetDesc()}, "GraphBuffer",
					ERHIAccess::VertexBufferRead);
				const auto GraphTexture = Builder.CreateTexture(
					FRDGTextureDesc{.Texture = TextureDesc}, "GraphTexture",
					ERHIAccess::GraphicsShaderRead);
				const auto Copy = RDGTest::AddPass(Builder, "Copy", ERDGPassType::Copy,
					RDGTest::FBufferTexture{
						{GraphBuffer, 0, 64, ERDGUse::Write, ERHIAccess::TransferWrite, true},
						{GraphTexture, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Write, ERHIAccess::TransferWrite, true}});
				RDGTest::AddPass(Builder, "Consume", ERDGPassType::Graphics,
					RDGTest::FBufferTexture{
						{GraphBuffer, 0, 64, ERDGUse::Read, ERHIAccess::VertexBufferRead},
						{GraphTexture, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
				{
					FTransitionTestRDGAllocator Allocator(Buffer, Texture);

					Builder.Execute(Commands, &Allocator);

				}
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);

				auto* VulkanBuffer = static_cast<FVulkanBuffer*>(Buffer.GetReference());
				ASSERT_EQ(FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Builder).size(), Builder.GetExecutionPlan().Batches.size());
				for (const auto& LogicalSignal : FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Builder))
				{
					EXPECT_EQ(LogicalSignal.GetState(), ERHIGPUSubmissionState::Submitted);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(LogicalSignal), FRHIGPUSyncPointBackend::GetPoint(FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Builder).back()));
				}
				auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture.GetReference());
				EXPECT_EQ(VulkanBuffer->GetTrackedAccess().Access, ERHIAccess::VertexBufferRead);
				EXPECT_EQ(VulkanTexture->GetTrackedAccess().Access, ERHIAccess::GraphicsShaderRead);

				// Mip one already has its requested access. The epilogue reconciles
				// mip zero on both graphs without defining its contents.
				FRDGBuilder Reimport;
				const auto Imported = Reimport.RegisterExternalTexture(Texture, "PublishedMip",
					ERHIAccess::Tracked, ERHIAccess::TransferWrite);
				RDGTest::AddPass(Reimport, "OverwriteMip", ERDGPassType::Copy,
					RDGTest::FTexture{{Imported, {ERHITextureAspect::Color, 1, 1, 0, 1},
						ERDGUse::Write, ERHIAccess::TransferWrite, true}});
				Reimport.Execute(Commands);
				EXPECT_EQ(Reimport.GetStatistics().TextureTransitions, 2u);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(VulkanTexture->GetTrackedAccess().Access, ERHIAccess::TransferWrite);

				FRDGBuilder Compact;
				const auto CompactTexture = Compact.RegisterExternalTexture(Texture, "CompactTexture",
					ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				RDGTest::AddPass(Compact, "CompactWrite", ERDGPassType::Copy,
					RDGTest::FTexture{{CompactTexture, {ERHITextureAspect::Color, 0, 2, 0, 1}, ERDGUse::Write, ERHIAccess::TransferWrite, true}});
				Compact.Execute(Commands);

				EXPECT_EQ(Compact.GetStatistics().TextureTransitions, 2u);
				EXPECT_EQ(Compact.GetStatistics().TextureTransitionSubresources, 4u);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(VulkanTexture->GetTrackedAccess().Access, ERHIAccess::GraphicsShaderRead);

				FRDGBuilder Next;
				const auto External = Next.RegisterExternalBuffer(Buffer, "ExternalHandoff",
					ERHIAccess::VertexBufferRead, ERHIAccess::TransferWrite);
				RDGTest::AddPass(Next, "Rewrite", ERDGPassType::Copy,
					RDGTest::FBuffer{{External, 0, 64, ERDGUse::Write, ERHIAccess::TransferWrite, true}});
				Next.Execute(Commands);

				ASSERT_EQ(Next.GetPasses()[0].Barriers.GetBufferTransitions().size(), 1u);
				EXPECT_EQ(Next.GetPasses()[0].Barriers.GetBufferTransitions()[0].ExpectedBefore,
					ERHIAccess::VertexBufferRead);
				const auto CommandCount = Commands.WaitAndGetNumRecordedCommands();
				EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), CommandCount);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(VulkanBuffer->GetTrackedAccess().Access, ERHIAccess::TransferWrite);
			}
			Buffer = nullptr;
			Texture = nullptr;
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}
} // namespace Durin::VulkanRHI
