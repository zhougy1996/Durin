#include "Backend/RHIValidation.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "../../RDGTestParameters.h"

#include "PCH.VulkanRHI.h"
#include "VulkanResourceState.h"

#include <barrier>
#include <gtest/gtest.h>

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "RHIGlobals.h"
#include "RDG/RDG.h"
#include "RDG/RDGTextureTransfer.h"
#include "RDG/RDGParameterStruct.h"
#include "VulkanAliasImageAllocator.h"
#include "VulkanRHITestEnvironment.h"

namespace Durin::VulkanRHI
{
	namespace
	{

		struct FGraphSampleBoundaryParameters final
		{
			std::array<FRDGTextureAccess, 2> Inputs;
			static auto GetStructMetadata() -> const FShaderParametersMetadata*
			{
				static const std::array Members{
					RDG_MEMBER(FGraphSampleBoundaryParameters, Inputs)};
				static const auto Metadata = MakeInlineShaderParametersMetadata<FGraphSampleBoundaryParameters>(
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

			auto Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
				-> std::unique_ptr<FRDGReservation> override
			{
				for (const auto& Request : Requests)
				{
					auto& Allocation = Writer.Bind(Request.ResourceId);
					if (Request.Kind == ERDGResourceKind::Texture) Allocation.Texture = Texture;
					else Allocation.Buffer = Buffer;
				}
				return {};
			}

		private:
			FBufferRHIRef Buffer;
			FTextureRHIRef Texture;
		};
	} // namespace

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

	TEST(FVulkanResourceTransitionTests,
		DualUseTextureDescriptorLayoutFollowsBindingAndExactTrackedRange)
	{
		EXPECT_EQ(GetVulkanDescriptorImageLayout(ERHIBindingType::StorageImage),
			vk::ImageLayout::eGeneral);
		EXPECT_EQ(GetVulkanDescriptorImageLayout(ERHIBindingType::Texture),
			vk::ImageLayout::eShaderReadOnlyOptimal);
	}

	TEST(FVulkanResourceTransitionTests, MergedReadsSatisfyBindingsButTransitionsRequireExactSource)
	{
		const auto State = MapVulkanResourceState(SampledDepthRead);
		EXPECT_EQ(State.Layout, vk::ImageLayout::eDepthStencilReadOnlyOptimal);
		EXPECT_TRUE(bool(State.AccessMask2 & vk::AccessFlagBits2::eDepthStencilAttachmentRead));
		EXPECT_TRUE(bool(State.AccessMask2 & vk::AccessFlagBits2::eShaderRead));
	}

	TEST(FVulkanResourceTransitionTests, GraphicsPrimariesEncodeInterleavedBarriersAndCopies)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				constexpr auto Write = ERHIAccess::TransferWrite;
				constexpr auto Read = ERHIAccess::TransferRead;
				constexpr auto Sample = ERHIAccess::GraphicsShaderRead;
				constexpr auto Discard = ERHIAccess::Discard;
				SCOPED_TRACE(Mode);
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
				Commands.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Source.GetReference(), Write, ERHIPipeline::Graphics}});
				Commands.Transition(std::array{FRHITransitionInfo::Whole(Output, Discard, Write), FRHITransitionInfo::Whole(Texture, Discard, Write)});

				// Record before the preceding publication has replayed. Both lists
				// must read that version, even when they share a translation job.
				FRHICommandList A, B;
				A.SwitchPipeline(ERHIPipeline::Graphics);
				A.TransitionInternal(std::array{FRHITransitionInfo{Source, ERHIAccess::Tracked, Read},
					FRHITransitionInfo{Middle, ERHIAccess::Tracked, Write},
					FRHITransitionInfo::Whole(Texture, ERHIAccess::Tracked, Sample)});
				A.CopyBuffer(Source, Middle, std::array{FRHIBufferCopyRegion{8, 12, 16}});
				A.TransitionInternal({Source, Read, ERHIAccess::Tracked});
				A.FinishRecording();
				B.SwitchPipeline(ERHIPipeline::Graphics);
				B.TransitionInternal(std::array{FRHITransitionInfo{Middle, Write, Read},
					FRHITransitionInfo::Whole(Texture, Sample, ERHIAccess::Tracked)});
				B.CopyBuffer(Middle, Output, std::array{FRHIBufferCopyRegion{12, 4, 16}});
				B.TransitionInternal({Output, Write, Read});
				B.FinishRecording();

				Commands.QueueCommandList(std::move(A));
				Commands.QueueCommandList(std::move(B));
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				Commands.CopyBufferToTexture(Output, Texture, std::array{FRHIBufferTextureCopyRegion{
					.BufferOffset = 4, .TextureExtent = {4, 1, 1}}});
				Commands.Transition({Texture, Write, Sample});
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
				const auto Bytes = std::as_bytes(std::span{Expected});
				EXPECT_EQ(Actual, FByteBuffer(Bytes.begin(), Bytes.end()));
			});
		}
	}

	using FVulkanThreadedResourceTransitionTests = TVulkanRHITest<ERHIExecutionMode::Threaded>;
	using FVulkanInlineResourceTransitionTests = TVulkanRHITest<ERHIExecutionMode::Inline>;

	TEST_F(FVulkanInlineResourceTransitionTests, DeferredCopiesRequireSourceAndDestinationAccess)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		auto Replay = [](bool bWrongSource) {
			RunVulkanTestFrame([&] {
				auto Source = RHICreateBuffer(FRHIBufferCreateDesc::Create(
					"CopySource", 64, 4, EBufferUsageFlags::SourceCopy));
				auto Destination = RHICreateBuffer(FRHIBufferCreateDesc::Create(
					"CopyDestination", 64, 4, EBufferUsageFlags::DestinationCopy));
				ASSERT_TRUE(Source && Destination);
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				FRHICommandList Copy;
				Copy.SwitchPipeline(ERHIPipeline::Graphics);
				Copy.CopyBuffer(Source, Destination, std::array{
					FRHIBufferCopyRegion{0, 0, 16}, FRHIBufferCopyRegion{32, 32, 16}});
				Copy.FinishRecording();
				if (bWrongSource)
					Commands.Transition({Destination, ERHIAccess::Discard, ERHIAccess::TransferWrite});
				else
					Commands.Transition({Source, ERHIAccess::Discard, ERHIAccess::TransferRead});
				Commands.QueueCommandList(std::move(Copy));
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			});
		};
		EXPECT_DEATH(Replay(true), "Copy source region 0");
		EXPECT_DEATH(Replay(false), "Copy destination region 0");
#endif
	}

	TEST_F(FVulkanThreadedResourceTransitionTests, PartialUploadSurvivesVertexBinding)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("OrderedUpload", 64, 4,
				EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::SourceCopy));
			ASSERT_TRUE(Buffer);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			constexpr auto Vertex = ERHIAccess::VertexBufferRead;
			constexpr auto Write = ERHIAccess::TransferWrite;
			Commands.Transition({Buffer, ERHIAccess::Discard, Vertex});
			Commands.BindVertexBuffer(0, Buffer, 0);
			const std::array<std::byte, 16> Patch{std::byte{19}};
			Commands.WriteBuffer(Buffer, 16, Patch);
			Commands.TransitionInternal({Buffer, Write, Vertex});
			Commands.BindVertexBuffer(0, nullptr, 0);
			Commands.Transition({Buffer, Vertex, ERHIAccess::TransferRead});
			FRHIGPUBufferReadback Copy;
			Copy.EnqueueCopy(Commands, Buffer, Patch.size(), 16);
			ASSERT_TRUE(Copy.Wait(Commands));
			const auto* Data = Copy.Lock(Patch.size());
			ASSERT_TRUE(Data);
			EXPECT_EQ(std::memcmp(Data, Patch.data(), Patch.size()), 0);
			Copy.Unlock();
		});
	}

	TEST_F(FVulkanThreadedResourceTransitionTests, GraphAttachmentBoundariesReplayExactViews)
	{
		RunVulkanTestFrame([&] {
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
					Parameters->Output[0].ClearValue = FClearValueBinding(Reuse == 0 ? 1.0f : 0.0f,
						Reuse == 0 ? 0.0f : 1.0f, 0.0f, 1.0f);
					Parameters->DepthStencil.ClearValue = FClearValueBinding(0.25f, 0u);
					Graph.AddPass(Load == ERHIRenderTargetLoadAction::Clear ? "Clear" : "Load",
						Parameters, ERDGPassFlags::Raster, [](FRHICommandListImmediate& List,
							const FRenderTargetBindingSlots&) {
							EXPECT_TRUE(List.IsInsideRenderPass());
						});
				}
				auto Parameters = Graph.AllocParameters<FGraphSampleBoundaryParameters>();
				Parameters->Inputs[0] = {ColorHandle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERHIAccess::GraphicsShaderRead};
				Parameters->Inputs[1] = {DepthHandle, {ERHITextureAspect::Depth, 1, 1, 0, 1}, ERHIAccess::GraphicsShaderRead};
				Graph.AddPass("Sample", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
					[](FRHICommandListImmediate&, const FGraphSampleBoundaryParameters& Values) {
						EXPECT_NE(Values.Inputs[0].Texture->GetRHI(), nullptr);
						EXPECT_NE(Values.Inputs[1].Texture->GetRHI(), nullptr);
					});
				Graph.Execute(Commands);

				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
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
		});
	}

	TEST_F(FVulkanInlineResourceTransitionTests, HardwareRecordsBufferAndDisjointTextureTransitions)
	{
		RunVulkanTestFrame([&] {
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = RHICreateBuffer(FRHIBufferCreateDesc::Create(
				"TransitionHardwareBuffer", 64, 4,
				EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer));
			FTextureRHIRef Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D(
				"TransitionHardwareTexture", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Buffer && Texture);

			const FRHITextureSubresourceRange Mip{ERHITextureAspect::Color, 1, 1, 0, 1};
			Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::TransferWrite});
			Commands.TransitionInternal({Texture.GetReference(), Mip, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			Commands.Transition({Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			Commands.TransitionInternal({Texture.GetReference(), Mip, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			std::vector<FRHITransitionInfo> BurstWriteTransitions;
			std::vector<FRHITransitionInfo> BurstReadTransitions;
			std::array<FBufferRHIRef, 64> BurstBuffers;
			for (auto& BurstBuffer : BurstBuffers)
			{
				BurstBuffer = RHICreateBuffer(FRHIBufferCreateDesc::Create("TransitionBurstBuffer", 64, 1,
					EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer));
				ASSERT_TRUE(BurstBuffer);
				BurstWriteTransitions.push_back({BurstBuffer.GetReference(),
					ERHIAccess::Discard, ERHIAccess::TransferWrite});
				BurstReadTransitions.push_back({BurstBuffer.GetReference(),
					ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			}
			Commands.TransitionInternal(BurstWriteTransitions);
			Commands.TransitionInternal(BurstReadTransitions);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			if (GDynamicRHI->RHIGetCapabilities()->bSupportsSynchronization2)
			{
				Commands.Transition({Buffer.GetReference(), ERHIAccess::VertexBufferRead, ERHIAccess::TransferWrite});
				Commands.Transition({Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
				Commands.TransitionInternal({Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferWrite});
				Commands.TransitionInternal({Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
				for (FRHITransitionInfo& Transition : BurstWriteTransitions)
					Transition.ExpectedBefore = ERHIAccess::VertexBufferRead;
				Commands.TransitionInternal(BurstWriteTransitions);
				Commands.TransitionInternal(BurstReadTransitions);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
			}
		});
	}

	TEST_F(FVulkanThreadedResourceTransitionTests, TransientBufferAliasingPreservesCopiedBytes)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Desc = FRHIBufferCreateDesc::Create("AliasedBuffer", 64, 4,
				EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy);
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			auto Root = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(Root);
			auto Alias = GDynamicRHI->RHICreateAliasedBuffer(Desc, Root);
			ASSERT_TRUE(Alias);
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
				Commands.Transition({Alias, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
				Commands.Transition({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::TransferWrite});
				Commands.CopyBufferToTexture(Alias, Texture, std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {4, 4, 1}}});
				Commands.AliasingBarrier({Alias, nullptr});
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
				EXPECT_EQ(Actual, Expected);
			}
		});
	}

	TEST_F(FVulkanThreadedResourceTransitionTests, IndependentPooledAndAliasedImagesPreservePixelsAcrossGraphs)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			for (const auto Kind : {ERDGBackingKind::Independent, ERDGBackingKind::Pooled, ERDGBackingKind::Transient})
			{
				FVulkanAliasImageAllocator Allocator;
				Allocator.Kind = Kind;
				auto Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D("AliasDepth", 8, 8, EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
				ASSERT_TRUE(Depth);
				for (uint32 Reuse = 0; Reuse != 2; ++Reuse)
				{
					FRDGBuilder Graph;
					const auto DepthHandle = Graph.RegisterExternalTexture(Depth, "Depth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
					auto Snapshot = std::make_shared<FByteBuffer>();
					for (uint32 Index = 0; Index != 3; ++Index)
					{
						const auto Color = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("AliasColor", 8, 8, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)}, std::format("Color{}", Index));
						auto Parameters = Graph.AllocParameters<FRenderTargetBindingSlots>();
						Parameters->Output[0] = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
						Parameters->DepthStencil = {DepthHandle, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
						Parameters->Output[0].ClearValue = FClearValueBinding(Reuse == 0 ? 1.0f : 0.0f, Reuse == 0 ? 0.0f : 1.0f, Index / 2.0f, 1.0f);
						Graph.AddPass(std::format("Clear{}", Index), Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
							[](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {});
						if (Index == 2)
							AddReadbackTexturePass(Graph, "SnapshotLastAlias", Color, {}, {8, 8, 1},
								[Snapshot](FByteBuffer Data) { *Snapshot = std::move(Data); });
					}
					Graph.Execute(Commands, &Allocator);

					Commands.BlockUntilGPUIdle();
					Commands.PollReadbacks();
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					const auto& Bytes = *Snapshot;
					ASSERT_EQ(Bytes.size(), 8u * 8u * 4u);
					for (size_t Index = 0; Index < Bytes.size(); Index += 4)
					{
						EXPECT_EQ(Bytes[Index], Reuse == 0 ? std::byte{255} : std::byte{0});
						EXPECT_EQ(Bytes[Index + 1], Reuse == 0 ? std::byte{0} : std::byte{255});
						EXPECT_EQ(Bytes[Index + 2], std::byte{255});
						EXPECT_EQ(Bytes[Index + 3], std::byte{255});
					}
				}
			}
		});
	}

	TEST_F(FVulkanInlineResourceTransitionTests, RenderGraphReimportsResourcesAcrossAccessChanges)
	{
		RunVulkanTestFrame([&] {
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
			{
				FRDGBuilder Builder;
				const auto GraphBuffer = Builder.CreateBuffer(
					FRDGBufferDesc{.Buffer = Buffer->GetDesc()}, "GraphBuffer",
					ERHIAccess::VertexBufferRead);
				const auto GraphTexture = Builder.CreateTexture(
					FRDGTextureDesc{.Texture = TextureDesc}, "GraphTexture",
					ERHIAccess::GraphicsShaderRead);
				const auto Copy = RDGTest::AddPass(Builder, "Copy",
					RDGTest::FBufferTexture{
						{GraphBuffer, ERHIAccess::TransferWrite, true},
						{GraphTexture, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERHIAccess::TransferWrite, true}}, ERDGPassFlags::Copy);
				RDGTest::AddPass(Builder, "Consume",
					RDGTest::FBufferTexture{
						{GraphBuffer, ERHIAccess::VertexBufferRead},
						{GraphTexture, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERHIAccess::GraphicsShaderRead}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
				{
					FTransitionTestRDGAllocator Allocator(Buffer, Texture);

					Builder.Execute(Commands, &Allocator);

				}
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);

				// Mip one already has its requested access. The epilogue reconciles
				// mip zero on both graphs without defining its contents.
				FRDGBuilder Reimport;
				const auto Imported = Reimport.RegisterExternalTexture(Texture, "PublishedMip",
					ERHIAccess::Tracked, ERHIAccess::TransferWrite);
				RDGTest::AddPass(Reimport, "OverwriteMip",
					RDGTest::FTexture{{Imported, {ERHITextureAspect::Color, 1, 1, 0, 1},
						ERHIAccess::TransferWrite, true}}, ERDGPassFlags::Copy);
				Reimport.Execute(Commands);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

				FRDGBuilder Compact;
				const auto CompactTexture = Compact.RegisterExternalTexture(Texture, "CompactTexture",
					ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				RDGTest::AddPass(Compact, "CompactWrite",
					RDGTest::FTexture{{CompactTexture, {ERHITextureAspect::Color, 0, 2, 0, 1}, ERHIAccess::TransferWrite, true}}, ERDGPassFlags::Copy);
				Compact.Execute(Commands);

				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

				FRDGBuilder Next;
				const auto External = Next.RegisterExternalBuffer(Buffer, "ExternalHandoff",
					ERHIAccess::VertexBufferRead, ERHIAccess::TransferWrite);
				RDGTest::AddPass(Next, "Rewrite",
					RDGTest::FBuffer{{External, ERHIAccess::TransferWrite, true}}, ERDGPassFlags::Copy);
				Next.Execute(Commands);

				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
			}
		});
	}
} // namespace Durin::VulkanRHI
