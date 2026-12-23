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
		CreateInfo.setImage(Image)
			.setViewType(InDesc.Dimension == ERHITextureViewDimension::Texture3D
				? vk::ImageViewType::e3D
				: (InDesc.Dimension == ERHITextureViewDimension::TextureCubeArray
				? vk::ImageViewType::eCubeArray
				: (InDesc.Dimension == ERHITextureViewDimension::TextureCube
				? vk::ImageViewType::eCube
				: (InDesc.Dimension == ERHITextureViewDimension::Texture2DArray
					? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D))))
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
