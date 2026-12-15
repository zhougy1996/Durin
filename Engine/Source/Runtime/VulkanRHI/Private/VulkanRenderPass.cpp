#include "VulkanRenderPass.h"

#include "Backend/RHICreation.h"

#include "VulkanCommandBuffer.h"
#include "VulkanContext.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanFramebuffer.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		auto ToVulkanLoadAction(ERHIRenderTargetLoadAction Action) -> vk::AttachmentLoadOp
		{
			switch (Action)
			{
			case ERHIRenderTargetLoadAction::Load: return vk::AttachmentLoadOp::eLoad;
			case ERHIRenderTargetLoadAction::Clear: return vk::AttachmentLoadOp::eClear;
			case ERHIRenderTargetLoadAction::DontCare: return vk::AttachmentLoadOp::eDontCare;
			}
			check(false);
			return vk::AttachmentLoadOp::eDontCare;
		}

		auto ToVulkanStoreAction(ERHIRenderTargetStoreAction Action) -> vk::AttachmentStoreOp
		{
			return Action == ERHIRenderTargetStoreAction::Store ? vk::AttachmentStoreOp::eStore : vk::AttachmentStoreOp::eDontCare;
		}

		auto ToVulkanLayout(ERHITextureLayout Layout) -> vk::ImageLayout
		{
			switch (Layout)
			{
			case ERHITextureLayout::Undefined: return vk::ImageLayout::eUndefined;
			case ERHITextureLayout::ColorAttachment: return vk::ImageLayout::eColorAttachmentOptimal;
			case ERHITextureLayout::DepthStencilReadOnly: return vk::ImageLayout::eDepthStencilReadOnlyOptimal;
			case ERHITextureLayout::DepthStencilAttachment: return vk::ImageLayout::eDepthStencilAttachmentOptimal;
			case ERHITextureLayout::ShaderReadOnly: return vk::ImageLayout::eShaderReadOnlyOptimal;
			case ERHITextureLayout::TransferSource: return vk::ImageLayout::eTransferSrcOptimal;
			case ERHITextureLayout::TransferDestination: return vk::ImageLayout::eTransferDstOptimal;
			case ERHITextureLayout::General: return vk::ImageLayout::eGeneral;
			case ERHITextureLayout::Present: return vk::ImageLayout::ePresentSrcKHR;
			}
			check(false);
			return vk::ImageLayout::eUndefined;
		}

		auto ToVulkanSampleCount(uint8 NumSamples) -> vk::SampleCountFlagBits
		{
			switch (NumSamples)
			{
			case 1: return vk::SampleCountFlagBits::e1;
			case 2: return vk::SampleCountFlagBits::e2;
			case 4: return vk::SampleCountFlagBits::e4;
			case 8: return vk::SampleCountFlagBits::e8;
			case 16: return vk::SampleCountFlagBits::e16;
			default: checkf(false, "Unsupported render target sample count: {}", NumSamples); return vk::SampleCountFlagBits::e1;
			}
		}

		auto MakeAttachment(const FRHIAttachmentLayout& Layout, bool bFallback = false, bool bDepth = false) -> vk::AttachmentDescription
		{
			auto ImageLayout = [bFallback, bDepth](ERHITextureLayout Value) {
				return bFallback && Value == ERHITextureLayout::Present ? vk::ImageLayout::eGeneral : ResolveDepthImageLayout(ToVulkanLayout(Value), bDepth);
			};
			return vk::AttachmentDescription()
				.setFormat(ToVulkan_PixelFormat(Layout.Format))
				.setSamples(ToVulkanSampleCount(Layout.NumSamples))
				.setLoadOp(ToVulkanLoadAction(Layout.LoadAction))
				.setStoreOp(ToVulkanStoreAction(Layout.StoreAction))
				.setStencilLoadOp(ToVulkanLoadAction(Layout.StencilLoadAction))
				.setStencilStoreOp(ToVulkanStoreAction(Layout.StencilStoreAction))
				.setInitialLayout(ImageLayout(Layout.InitialLayout))
				.setFinalLayout(ImageLayout(Layout.FinalLayout));
		}

	}

	FVulkanRenderPassKey::FVulkanRenderPassKey(const FRHIRenderTargetLayout& InLayout, uint32 InFallbackAttachments)
		: FallbackAttachments(InFallbackAttachments)
	{
		Layout.NumColorRenderTargets = InLayout.NumColorRenderTargets;
		Layout.bHasDepthStencil = InLayout.bHasDepthStencil;
		for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
		{
			Layout.ColorAttachments[Index] = InLayout.ColorAttachments[Index];
		}
		if (Layout.bHasDepthStencil)
		{
			Layout.DepthStencilAttachment = InLayout.DepthStencilAttachment;
		}
	}

	auto FVulkanRenderPassKeyHasher::operator()(const FVulkanRenderPassKey& Key) const -> size_t
	{
		return FRHIRenderTargetLayoutHasher{}(Key.Layout) ^ std::hash<uint32>{}(Key.FallbackAttachments);
	}

	FVulkanRenderPass::FVulkanRenderPass(FVulkanDevice& InDevice, const FVulkanRenderPassKey& InKey)
		: Device(InDevice)
		, Key(InKey)
	{
		std::vector<vk::AttachmentDescription> Attachments;
		std::vector<vk::AttachmentReference> ColorReferences;
		std::vector<vk::AttachmentReference> ResolveReferences;
		Attachments.reserve(MaxSimultaneousRenderTargets * 2 + 1);
		ColorReferences.reserve(Key.Layout.NumColorRenderTargets);
		ResolveReferences.reserve(Key.Layout.NumColorRenderTargets);

		vk::PipelineStageFlags SubpassStages{};
		vk::AccessFlags SubpassAccess{};

		for (uint32 Index = 0; Index < Key.Layout.NumColorRenderTargets; ++Index)
		{
			const auto& Color = Key.Layout.ColorAttachments[Index];
			ColorReferences.emplace_back(static_cast<uint32>(Attachments.size()), vk::ImageLayout::eColorAttachmentOptimal);
			Attachments.push_back(MakeAttachment(Color.RenderTarget, (Key.FallbackAttachments & (1u << (2 * Index))) != 0));
			SubpassStages |= vk::PipelineStageFlagBits::eColorAttachmentOutput;
			SubpassAccess |= vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite;

			if (Color.bHasResolveTarget)
			{
				ResolveReferences.emplace_back(static_cast<uint32>(Attachments.size()), vk::ImageLayout::eColorAttachmentOptimal);
				Attachments.push_back(MakeAttachment(Color.ResolveTarget, (Key.FallbackAttachments & (2u << (2 * Index))) != 0));
			}
			else
			{
				ResolveReferences.emplace_back(VK_ATTACHMENT_UNUSED, vk::ImageLayout::eUndefined);
			}
		}

		vk::AttachmentReference DepthReference;
		if (Key.Layout.bHasDepthStencil)
		{
			const bool bReadOnly = IsReadOnlyDepthAccess(Key.Layout.DepthStencilAttachment.InitialAccess);
			DepthReference = vk::AttachmentReference(static_cast<uint32>(Attachments.size()), bReadOnly
				? vk::ImageLayout::eDepthStencilReadOnlyOptimal : vk::ImageLayout::eDepthStencilAttachmentOptimal);
			Attachments.push_back(MakeAttachment(Key.Layout.DepthStencilAttachment, false, true));
			SubpassStages |= vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests;
			SubpassAccess |= vk::AccessFlagBits::eDepthStencilAttachmentRead;
			if (!bReadOnly) SubpassAccess |= vk::AccessFlagBits::eDepthStencilAttachmentWrite;
			if (Key.Layout.DepthStencilAttachment.InitialAccess == SampledDepthRead)
			{
				SubpassStages |= vk::PipelineStageFlagBits::eFragmentShader;
				SubpassAccess |= vk::AccessFlagBits::eShaderRead;
			}
		}

		AttachmentCount = static_cast<uint32>(Attachments.size());
		vk::SubpassDescription Subpass;
		Subpass.setPipelineBindPoint(vk::PipelineBindPoint::eGraphics).setColorAttachments(ColorReferences);
		if (std::ranges::any_of(Key.Layout.ColorAttachments | std::views::take(Key.Layout.NumColorRenderTargets), &FRHIColorAttachmentLayout::bHasResolveTarget))
		{
			Subpass.setResolveAttachments(ResolveReferences);
		}
		if (Key.Layout.bHasDepthStencil)
		{
			Subpass.setPDepthStencilAttachment(&DepthReference);
		}

		// Dependencies participate in Vulkan render-pass compatibility. A PSO is reused across
		// load/store and layout variants, including passes whose external producer or consumer differs.
		const auto ExternalStages = vk::PipelineStageFlagBits::eAllCommands;
		const auto ExternalAccess = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
		std::array<vk::SubpassDependency, 2> Dependencies;
		Dependencies[0].setSrcSubpass(VK_SUBPASS_EXTERNAL).setDstSubpass(0)
			.setSrcStageMask(ExternalStages).setDstStageMask(SubpassStages)
			.setSrcAccessMask(ExternalAccess).setDstAccessMask(SubpassAccess)
			.setDependencyFlags(vk::DependencyFlagBits::eByRegion);
		Dependencies[1].setSrcSubpass(0).setDstSubpass(VK_SUBPASS_EXTERNAL)
			.setSrcStageMask(SubpassStages).setDstStageMask(ExternalStages)
			.setSrcAccessMask(SubpassAccess).setDstAccessMask(ExternalAccess)
			.setDependencyFlags(vk::DependencyFlagBits::eByRegion);

		vk::RenderPassCreateInfo CreateInfo;
		CreateInfo.setAttachments(Attachments).setSubpasses(Subpass).setDependencies(Dependencies);
		const auto Result = Device.GetHandle().createRenderPass(&CreateInfo, nullptr, &RenderPass);
		if (Result != vk::Result::eSuccess)
			TerminateVulkanFailure(Result, "Vulkan render pass creation");
		Device.GetRHI().GetDebugUtils().NameObjectLazy(RenderPass,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("RenderPass"); });
	}

	FVulkanRenderPass::~FVulkanRenderPass()
	{
		if (RenderPass)
		{
			if (bPublished)
				Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::RenderPass, RenderPass);
			else
				Device.GetHandle().destroyRenderPass(RenderPass);
		}
	}

	FVulkanRenderPassManager::FVulkanRenderPassManager(FVulkanDevice& InDevice)
		: Device(InDevice)
	{
	}

	FVulkanRenderPassManager::~FVulkanRenderPassManager()
	{
		ReleaseFramebuffers();
	}

	auto FVulkanRenderPassManager::ReleaseFramebuffers() -> void
	{
		std::unique_lock Lock(FramebufferMutex);
		Framebuffers.clear();
	}

	auto FVulkanRenderPassManager::GetOrCreateRenderPass(const FRHIRenderTargetLayout& InLayout, uint32 FallbackAttachments) -> FVulkanRenderPass*
	{
		checkf(InLayout.IsValid(), "Cannot create a Vulkan render pass from an invalid render target layout.");
		const FVulkanRenderPassKey Key(InLayout, FallbackAttachments);
		{
			std::shared_lock Lock(RenderPassMutex);
			if (const auto It = RenderPasses.find(Key); It != RenderPasses.end())
				return It->second.get();
		}
		std::unique_lock Lock(RenderPassMutex);
		if (const auto It = RenderPasses.find(Key); It != RenderPasses.end())
		{
			return It->second.get();
		}

		auto Metadata = Device.ReserveNativeMetadata(512 + sizeof(FVulkanRenderPass) + sizeof(FVulkanRenderPassKey));
		auto Candidate = std::make_unique<FVulkanRenderPass>(Device, Key);
		Candidate->MetadataReservation = std::move(Metadata);
		auto [It, bInserted] = RenderPasses.emplace(Key, std::move(Candidate));
		check(bInserted);
		It->second->bPublished = true;
		return It->second.get();
	}

	auto FVulkanRenderPassManager::GetOrCreateFramebuffer(const FRHIRenderPassInfo& RPInfo, const FVulkanRenderPass& RenderPass) -> FVulkanFramebuffer*
	{
		// Replay retains the attachments until all recording jobs have joined.
		// Invalidation uses the same lock as publication, never the recording path.
		auto Find = [&]() -> FVulkanFramebuffer* {
			for (const auto& Framebuffer : Framebuffers)
				if (Framebuffer->IsCompatibleWith(RenderPass, RPInfo)) return Framebuffer.get();
			return nullptr;
		};
		{
			std::shared_lock Lock(FramebufferMutex);
			if (auto* Existing = Find()) return Existing;
		}
		std::unique_lock Lock(FramebufferMutex);
		if (auto* Existing = Find()) return Existing;
		auto Candidate = std::make_unique<FVulkanFramebuffer>(Device, RPInfo, RenderPass);
		Framebuffers.push_back(std::move(Candidate));
		return Framebuffers.back().get();
	}

	auto FVulkanRenderPassManager::BeginRenderPass(FVulkanCommandListContext& Context,
		const FRHIRenderPassInfo& RPInfo, FVulkanRenderPass* RenderPass, FVulkanFramebuffer* Framebuffer, FName DebugName, vk::SubpassContents Contents) -> void
	{
		std::vector<vk::ClearValue> ClearValues(RenderPass->GetAttachmentCount());
		uint32 AttachmentIndex = 0;
		for (uint32 Index = 0; Index < RPInfo.RenderTargetLayout.NumColorRenderTargets; ++Index)
		{
			const auto& Clear = RPInfo.ColorClearValues[Index];
			check(Clear.Binding == EClearBinding::Color);
			ClearValues[AttachmentIndex++].setColor({Clear.ClearValue.Color[0], Clear.ClearValue.Color[1], Clear.ClearValue.Color[2], Clear.ClearValue.Color[3]});
			if (RPInfo.RenderTargetLayout.ColorAttachments[Index].bHasResolveTarget)
			{
				++AttachmentIndex;
			}
		}
		if (RPInfo.RenderTargetLayout.bHasDepthStencil)
		{
			const auto& Clear = RPInfo.DepthStencilClearValue;
			check(Clear.Binding == EClearBinding::DepthStencil);
			ClearValues[AttachmentIndex].setDepthStencil({Clear.ClearValue.DSValue.Depth, Clear.ClearValue.DSValue.Stencil});
		}
		Context.GetCommandBuffer()->BeginRenderPass(RenderPass, Framebuffer, ClearValues, DebugName, Contents);
	}

	auto FVulkanRenderPassManager::EndRenderPass(FVulkanCommandListContext& Context) -> void
	{
		Context.GetCommandBuffer()->EndRenderPass();
	}

	auto FVulkanRenderPassManager::NotifyDeletedImageView(vk::ImageView View) -> void
	{
		std::unique_lock Lock(FramebufferMutex);
		std::erase_if(Framebuffers, [View](const auto& Framebuffer) { return Framebuffer->ContainsView(View); });
	}

	auto FVulkanRenderPassManager::NotifyDeleted_Image(vk::Image Image) -> void
	{
		std::unique_lock Lock(FramebufferMutex);
		std::erase_if(Framebuffers, [Image](const auto& Framebuffer) { return Framebuffer->ContainsRenderTarget(Image); });
	}
} // namespace Durin::VulkanRHI
