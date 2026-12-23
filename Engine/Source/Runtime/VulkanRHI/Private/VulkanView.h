#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHIResources.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;

	// The shader view owns this record. The buffer only links it while live.
	struct FVulkanLinkedView
	{
		// PreviousLink points to the head or to the preceding view's Next.
		FVulkanLinkedView** PreviousLink = nullptr;
		FVulkanLinkedView* Next = nullptr;
		FRHIBufferViewDesc Desc;
		vk::DescriptorBufferInfo BufferInfo{};
		uint64 HandleId = 0;
		vk::BufferView Handle{};
		uint64 ViewId = 0;
	};

	template<class Role>
	class TVulkanShaderView final : public Role
	{
	public:
		TVulkanShaderView(FRHICommandListBase& RHICmdList, FVulkanDevice& InDevice, FRHIViewableResource* Resource, const FRHIViewDesc& Desc);
		TVulkanShaderView(FVulkanDevice& InDevice, FRHITexture* Texture, vk::ImageView Borrowed)
			: Role(Texture, FRHIViewDesc::CreateTextureSRV()), Device(InDevice), ImageView(Borrowed)
		{
			check(Texture->HasExternalBacking());
		}
		~TVulkanShaderView() override;
		auto GetBufferView() const -> const FVulkanLinkedView& { return *BufferView; }
		auto GetHandle() const -> vk::ImageView { return ImageView; }

	private:
		FVulkanDevice& Device;
		vk::ImageView ImageView{};
		std::unique_ptr<FVulkanLinkedView> BufferView;
	};

	// Borrows one Vulkan image/view pair owned by a non-RHI aggregate such as a swapchain.
	struct FVulkanView
	{
		vk::Image Image;
		vk::ImageView ImageView;
		FShaderResourceViewRHIRef SampledView;
		ERHIAccess PresentedAccess = ERHIAccess::None;
#if ENABLE_RHI_VALIDATION
		std::shared_ptr<RHIValidation::FTextureState> ValidationGeneration;
#endif
	};
}
