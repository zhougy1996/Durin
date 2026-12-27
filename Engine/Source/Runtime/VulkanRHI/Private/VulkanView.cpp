#include "VulkanView.h"

#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanResourceState.h"
#include "VulkanRenderPass.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"

namespace Durin::VulkanRHI
{
	auto FVulkanTexture::CreateImageView(const FRHITextureViewDesc& InDesc, vk::ImageView& ImageView) const -> vk::Result
	{
		vk::ImageViewCreateInfo CreateInfo;
		switch (InDesc.Dimension)
		{
		case ERHITextureViewDimension::Texture2D: CreateInfo.viewType = vk::ImageViewType::e2D; break;
		case ERHITextureViewDimension::Texture2DArray: CreateInfo.viewType = vk::ImageViewType::e2DArray; break;
		case ERHITextureViewDimension::Texture3D: CreateInfo.viewType = vk::ImageViewType::e3D; break;
		case ERHITextureViewDimension::TextureCube: CreateInfo.viewType = vk::ImageViewType::eCube; break;
		case ERHITextureViewDimension::TextureCubeArray: CreateInfo.viewType = vk::ImageViewType::eCubeArray; break;
		}
		CreateInfo.setImage(Image)
			.setFormat(ToVulkan_PixelFormat(InDesc.Format))
			.setSubresourceRange(vk::ImageSubresourceRange(
				ToVulkanAspectFlags(InDesc.Range.Aspects),
				InDesc.Range.FirstMip, InDesc.Range.NumMips,
				InDesc.Range.FirstArrayLayer, InDesc.Range.NumArrayLayers));
		const auto Result = Device.GetHandle().createImageView(&CreateInfo, nullptr, &ImageView);
		if (Result != vk::Result::eSuccess) { ImageView = nullptr; return Result; }
		Device.GetRHI().GetDebugUtils().NameObjectLazy(ImageView,
			[&] { return std::format("{}.ImageView", GetDebugName()); });
		return Result;
	}
}
