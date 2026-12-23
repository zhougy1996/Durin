#include "Backend/RHITextureUpload.h"
#include "RHITransition.h"
#include "Backend/RHICreation.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"
#include "VulkanTexture.h"
#include "VulkanSubmission.h"

#include "RHICommandList.h"
#include "VulkanBuffer.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanMemory.h"
#include "VulkanContext.h"
#include "VulkanCommandBuffer.h"
#include "VulkanView.h"
#include "VulkanRenderPass.h"

namespace Durin::VulkanRHI
{
	static auto PickSampleCount(const FRHITextureCreateDesc& InCreateDesc) -> vk::SampleCountFlagBits
	{
		switch (InCreateDesc.NumSamples)
		{
		case 1:
			return vk::SampleCountFlagBits::e1;
		case 2:
			return vk::SampleCountFlagBits::e2;
		case 4:
			return vk::SampleCountFlagBits::e4;
		case 8:
			return vk::SampleCountFlagBits::e8;
		case 16:
			return vk::SampleCountFlagBits::e16;
		default:
			DURIN_ERROR("Unsupported Vulkan texture sample count: value={}.", InCreateDesc.NumSamples);
			return vk::SampleCountFlagBits::e1;
		}
	}

	static auto BuildTextureImageCreateInfo(const FRHITextureCreateDesc& CreateDesc)
		-> vk::ImageCreateInfo
	{
		check(CreateDesc.Dimension == ETextureDimension::Texture2D
			|| CreateDesc.Dimension == ETextureDimension::Texture2DArray
			|| CreateDesc.Dimension == ETextureDimension::Texture3D
			|| CreateDesc.Dimension == ETextureDimension::TextureCube);
		vk::ImageUsageFlags Usage{};
		if (EnumHasAnyFlags(CreateDesc.Flags, ETextureCreateFlags::ShaderResource))
		{
			Usage |= vk::ImageUsageFlagBits::eSampled;
		}
		if (EnumHasAnyFlags(CreateDesc.Flags, ETextureCreateFlags::DestinationCopy))
		{
			Usage |= vk::ImageUsageFlagBits::eTransferDst;
		}
		if (EnumHasAnyFlags(CreateDesc.Flags,
			ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ResolveTargetable))
		{
			Usage |= vk::ImageUsageFlagBits::eColorAttachment;
		}
		if (EnumHasAnyFlags(CreateDesc.Flags, ETextureCreateFlags::DepthStencilTargetable))
		{
			Usage |= vk::ImageUsageFlagBits::eDepthStencilAttachment;
		}
		if (EnumHasAnyFlags(CreateDesc.Flags, ETextureCreateFlags::Storage))
		{
			Usage |= vk::ImageUsageFlagBits::eStorage;
		}
		if (EnumHasAnyFlags(CreateDesc.Flags,
			ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback))
		{
			Usage |= vk::ImageUsageFlagBits::eTransferSrc;
		}

		vk::ImageCreateInfo Result;
		Result.setImageType(CreateDesc.Dimension == ETextureDimension::Texture3D
				? vk::ImageType::e3D : vk::ImageType::e2D)
			.setFormat(ToVulkan_PixelFormat(CreateDesc.Format))
			.setExtent(ToVulkan_Extent3D(CreateDesc.GetSize()))
			.setArrayLayers(CreateDesc.ArraySize)
			.setMipLevels(CreateDesc.NumMips)
			.setSamples(PickSampleCount(CreateDesc))
			.setTiling(vk::ImageTiling::eOptimal)
			.setUsage(Usage)
			.setSharingMode(vk::SharingMode::eExclusive)
			.setInitialLayout(vk::ImageLayout::eUndefined);
		if (CreateDesc.Dimension == ETextureDimension::TextureCube)
		{
			Result.setFlags(vk::ImageCreateFlagBits::eCubeCompatible);
		}
		return Result;
	}

	static auto NormalizeTextureCreateDesc(FRHITextureCreateDesc Desc) -> FRHITextureCreateDesc
	{
		if (EnumHasAnyFlags(Desc.Flags,
			ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage))
		{
			Desc.Flags |= ETextureCreateFlags::DestinationCopy;
		}
		if (EnumHasAnyFlags(Desc.Flags, ETextureCreateFlags::CPUReadback))
		{
			Desc.Flags |= ETextureCreateFlags::SourceCopy;
		}
		return Desc;
	}

	FVulkanTexture::FVulkanTexture(FVulkanDevice& InDevice, const FRHITextureCreateDesc& InCreateDesc,
		vk::Result* OutResult, FVulkanTexture* AliasSource)
		: FRHITexture(InCreateDesc)
		, Device(InDevice)
		, OwnerType(EImageOwnerType::LocalOwner)
		, Format(ToVulkan_PixelFormat(InCreateDesc.Format))
		, CreateFlags(InCreateDesc.Flags)
		, StateTracker(InCreateDesc.NumMips, InCreateDesc.ArraySize)
		, DebugName(Device.GetRHI().GetDebugUtils().CanNameObjects()
			? (InCreateDesc.DebugName ? std::string(InCreateDesc.DebugName)
				: Device.GetRHI().GetDebugUtils().MakeInternalName("Image")) : std::string{})
	{
		const bool bDepthStencil = EnumHasAnyFlags(InCreateDesc.Flags, ETextureCreateFlags::DepthStencilTargetable);
		const bool bStorage = EnumHasAnyFlags(InCreateDesc.Flags, ETextureCreateFlags::Storage);
		checkf(!bStorage || !bDepthStencil, "Vulkan storage images do not support depth/stencil textures in this RHI");
		checkf(!bStorage || InCreateDesc.NumSamples == 1, "Vulkan storage images must be single-sampled");
		bAllowAliasing = InCreateDesc.Aliasing == ERHITransientAliasing::Enabled || AliasSource != nullptr;
		auto ImageInfo = BuildTextureImageCreateInfo(InCreateDesc);
		if (bAllowAliasing || AliasSource) ImageInfo.flags |= vk::ImageCreateFlagBits::eAlias;

		FVulkanMemoryManager& MemoryManager = InDevice.GetMemoryManager();
		vk::Result ImageResult;
		if (AliasSource)
		{
			require(AliasSource->bAllowAliasing && !AliasSource->HasExternalBacking() && &AliasSource->Device == &Device);
			AliasOwner = AliasSource->AliasOwner ? AliasSource->AliasOwner.GetReference() : AliasSource;
			Allocation = AliasSource->Allocation;
			ImageResult = MemoryManager.CreateAliasingImage(Allocation, ImageInfo, Image);
		}
		else ImageResult = MemoryManager.CreateImage(Allocation, Image,
			EVulkanAllocationClassCandidate::DeviceLocal, ImageInfo, DebugName.c_str(), bAllowAliasing);
		if (OutResult) *OutResult = ImageResult;
		if (ImageResult != vk::Result::eSuccess)
		{
			Image = nullptr;
			Allocation = {};
			if (!OutResult) TerminateVulkanFailure(ImageResult, "Vulkan texture allocation");
		}
		if (!Image) return;

		const auto ShaderDesc = MakeDefaultTextureViewDesc(*this, bStorage
			? ERHITextureViewUsage::Storage : ERHITextureViewUsage::Sampled);
		if (bStorage || EnumHasAnyFlags(CreateFlags, ETextureCreateFlags::ShaderResource))
			ImageResult = CreateImageView(ShaderDesc, DefaultView);

		if (ImageResult == vk::Result::eSuccess && (bDepthStencil || EnumHasAnyFlags(CreateFlags,
			ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ResolveTargetable)))
		{
			const auto AttachmentDesc = MakeDefaultTextureViewDesc(*this, bDepthStencil
				? ERHITextureViewUsage::DepthStencilAttachment : ERHITextureViewUsage::ColorAttachment);
			if (DefaultView && ShaderDesc.Dimension == AttachmentDesc.Dimension && ShaderDesc.Range == AttachmentDesc.Range)
				DefaultAttachmentView = DefaultView;
			else if (IsTextureViewDescValid(this, AttachmentDesc))
				ImageResult = CreateImageView(AttachmentDesc, DefaultAttachmentView);
		}
		if (OutResult) *OutResult = ImageResult;
		else if (ImageResult != vk::Result::eSuccess) TerminateVulkanFailure(ImageResult, "Vulkan default image view creation");
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Image, [&] { return std::string_view(DebugName); });
	}

	FVulkanTexture::FVulkanTexture(FVulkanDevice& InDevice, vk::Image InImage)
		: Image(InImage)
		, Device(InDevice)
		, OwnerType(EImageOwnerType::ExternalOwner)
		, CreateFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
		, StateTracker(1, 1)
		, DebugName(Device.GetRHI().GetDebugUtils().CanNameObjects()
			? Device.GetRHI().GetDebugUtils().MakeInternalName("SwapchainImage") : std::string{})
	{
		Flags = CreateFlags;
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Image, [&] { return std::string_view(DebugName); });
	}

	FVulkanTexture::~FVulkanTexture()
	{
		CheckRHIExecutionThread();
		for (const auto& Entry : AttachmentViews)
		{
			Device.GetRenderPassManager().NotifyDeletedImageView(Entry.second);
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::ImageView, Entry.second);
		}
		if (DefaultAttachmentView)
		{
			Device.GetRenderPassManager().NotifyDeletedImageView(DefaultAttachmentView);
			if (DefaultAttachmentView != DefaultView)
				Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::ImageView, DefaultAttachmentView);
		}
		if (DefaultView)
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::ImageView, DefaultView);
		if (OwnerType == EImageOwnerType::LocalOwner)
		{
			constexpr ETextureCreateFlags FramebufferAttachmentFlags =
				ETextureCreateFlags::RenderTargetable |
				ETextureCreateFlags::DepthStencilTargetable |
				ETextureCreateFlags::ResolveTargetable;
			if (Image && EnumHasAnyFlags(CreateFlags, FramebufferAttachmentFlags))
			{
				Device.NotifyDeleted_Image(Image);
			}
			if (Image && AliasOwner)
			{
				Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::Image, Image);
			}
			else if (Image && Allocation.IsValid())
			{
				Device.GetDeferredDeletionQueue().EnqueueResource(
					FDeferredDeletionQueue::EType::Image, Image, Allocation);
			}
		}
	}

	auto FVulkanTexture::GetMemoryPropertyFlags() const
		-> vk::MemoryPropertyFlags
	{
		return Device.GetMemoryManager().GetMemoryType(Allocation).propertyFlags;
	}

	FVulkanSampler::FVulkanSampler(FVulkanDevice& InDevice, const FRHISamplerDesc& InDesc, vk::Result& OutResult)
		: Device(InDevice)
	{
		const float MaxAnisotropy = InDesc.MaxAnisotropy >= 1.0f ? InDesc.MaxAnisotropy : 1.0f;

		vk::SamplerCreateInfo SamplerInfo;
		SamplerInfo.setMagFilter(ToVulkan_SamplerFilter(InDesc.MagFilter))
			.setMinFilter(ToVulkan_SamplerFilter(InDesc.MinFilter))
			.setMipmapMode(ToVulkan_SamplerMipmapMode(InDesc.MipmapMode))
			.setAddressModeU(ToVulkan_SamplerAddressMode(InDesc.AddressU))
			.setAddressModeV(ToVulkan_SamplerAddressMode(InDesc.AddressV))
			.setAddressModeW(ToVulkan_SamplerAddressMode(InDesc.AddressW))
			.setMipLodBias(InDesc.MipLodBias)
			.setAnisotropyEnable(InDesc.bEnableAnisotropy)
			.setMaxAnisotropy(MaxAnisotropy)
			.setCompareEnable(InDesc.bEnableCompare)
			.setCompareOp(ToVulkan_SamplerCompareOp(InDesc.CompareOp))
			.setMinLod(InDesc.MinLod)
			.setMaxLod(InDesc.MaxLod)
			.setBorderColor(ToVulkan_SamplerBorderColor(InDesc.BorderColor))
			.setUnnormalizedCoordinates(InDesc.bUnnormalizedCoordinates);

		OutResult = Device.GetHandle().createSampler(&SamplerInfo, nullptr, &Sampler);
		if (OutResult != vk::Result::eSuccess) { Sampler = nullptr; return; }
		Device.GetRHI().GetDebugUtils().NameObjectLazy(Sampler,
			[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("Sampler"); });
	}

	FVulkanSampler::~FVulkanSampler()
	{
		CheckRHIExecutionThread();
		if (Sampler)
		{
			Device.GetDeferredDeletionQueue().EnqueueResource(
				FDeferredDeletionQueue::EType::Sampler, Sampler);
		}
	}

	auto FVulkanDynamicRHI::RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef
	{
		if (!Source) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		const auto Normalized = NormalizeTextureCreateDesc(Desc);
		const auto* NativeSource = static_cast<FVulkanTexture*>(Source);
		if (!NativeSource->IsAliasable() || !IsNormalizedTextureSupported(Normalized)
			|| Source->GetDimension() != Normalized.Dimension || Source->GetFlags() != Normalized.Flags
			|| Source->GetSizeX() != uint32(Normalized.Extent.x) || Source->GetSizeY() != uint32(Normalized.Extent.y)
			|| Source->GetSizeZ() != Normalized.Depth || Source->GetArraySize() != Normalized.ArraySize
			|| Source->GetNumMips() != Normalized.NumMips || Source->GetNumSamples() != Normalized.NumSamples
			|| Source->GetFormat() != Normalized.Format) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		vk::Result Result;
		FTextureRHIRef Texture = new FVulkanTexture(*Device, Normalized, &Result, static_cast<FVulkanTexture*>(Source));
		if (Result != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(Result, "Vulkan aliased texture allocation");
		}
		return Texture;
	}

	auto FVulkanDynamicRHI::RHICreateTexture(FRHICommandListBase& RHICmdList, const FRHITextureCreateDesc& CreateDesc) noexcept -> FTextureRHIRef
	{
#if DO_CHECK
		const auto ValidationResult = ValidateTextureCreateDesc(CreateDesc);
		checkf(ValidationResult, "Invalid RHI texture create description: {}", ToString(ValidationResult.error()));
#endif
		const FRHITextureCreateDesc NormalizedDesc = NormalizeTextureCreateDesc(CreateDesc);
		if (!IsNormalizedTextureSupported(NormalizedDesc))
		{
			DURIN_ERROR("Failed to create Vulkan texture '{}': unsupported format or usage", CreateDesc.DebugName ? CreateDesc.DebugName : "<unnamed>");
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		}
		vk::Result CreationResult;
		FTextureRHIRef Texture = new FVulkanTexture(*Device, NormalizedDesc, &CreationResult);
		if (CreationResult != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(CreationResult, "Vulkan texture allocation");
		}
		// Transient images get their first layout only after acquiring the allocation.
		if (NormalizedDesc.Aliasing == ERHITransientAliasing::Disabled
			&& EnumHasAnyFlags(NormalizedDesc.Flags, ETextureCreateFlags::Storage))
		{
			RHICmdList.InitializeTexture(Texture.GetReference());
		}
		return Texture;
	}

	auto FVulkanDynamicRHI::InitializeTexture(
		FVulkanCommandListContext& Context,
		FRHITexture* Texture) -> void
	{
		CheckRHIExecutionThread();
		auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture);
		check(VulkanTexture);
		if (!EnumHasAnyFlags(VulkanTexture->CreateFlags, ETextureCreateFlags::Storage))
		{
			return;
		}
		const std::array Transition{FRHITransitionInfo::Whole(
			VulkanTexture, ERHIAccess::Discard, ERHIAccess::GraphicsShaderReadWrite)};
		Context.GetHighestLevelContext().RHITransition(Transition);
		Context.GetHighestLevelContext().RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{VulkanTexture,
			ERHIAccess::GraphicsShaderReadWrite, Context.GetPipeline()}});
	}

	auto FVulkanDynamicRHI::RHIIsTextureSupported(const FRHITextureCreateDesc& CreateDesc) const -> bool
	{
#if DO_CHECK
		const auto ValidationResult = ValidateTextureCreateDesc(CreateDesc);
		checkf(ValidationResult,
			"Invalid RHI texture create description: {}", ToString(ValidationResult.error()));
#endif
		return IsNormalizedTextureSupported(NormalizeTextureCreateDesc(CreateDesc));
	}

	auto FVulkanDynamicRHI::IsNormalizedTextureSupported(const FRHITextureCreateDesc& CreateDesc) const -> bool
	{
		const FRHICapabilities* Capabilities = RHIGetCapabilities();
		if (Capabilities == nullptr) return false;
		const bool bTexture2D = CreateDesc.Dimension == ETextureDimension::Texture2D;
		const bool bTexture2DArray =
			CreateDesc.Dimension == ETextureDimension::Texture2DArray;
		const bool bTexture3D = CreateDesc.Dimension == ETextureDimension::Texture3D;
		const bool bTextureCube = CreateDesc.Dimension == ETextureDimension::TextureCube;
		if ((!bTexture2D && !bTexture2DArray && !bTexture3D && !bTextureCube)
			|| (bTexture2D && !EnumHasAnyFlags(Capabilities->SupportedTextureDimensions,
				ERHITextureDimensionFlags::Texture2D))
			|| (bTexture2DArray && !EnumHasAnyFlags(
				Capabilities->SupportedTextureDimensions,
				ERHITextureDimensionFlags::Texture2DArray))
			|| (bTexture3D && !EnumHasAnyFlags(Capabilities->SupportedTextureDimensions,
				ERHITextureDimensionFlags::Texture3D))
			|| (bTextureCube && !EnumHasAnyFlags(Capabilities->SupportedTextureDimensions,
				ERHITextureDimensionFlags::TextureCube)))
		{
			return false;
		}
		const uint32 DimensionLimit = bTexture3D
			? Capabilities->MaxTextureDimension3D
			: (bTextureCube ? Capabilities->MaxTextureDimensionCube
				: Capabilities->MaxTextureDimension2D);
		if (static_cast<uint32>(CreateDesc.Extent.x) > DimensionLimit
			|| static_cast<uint32>(CreateDesc.Extent.y) > DimensionLimit
			|| (bTexture3D && CreateDesc.Depth > DimensionLimit)
			|| (!bTexture3D && CreateDesc.ArraySize > Capabilities->MaxTextureArrayLayers))
		{
			return false;
		}

		const vk::ImageCreateInfo ImageInfo = BuildTextureImageCreateInfo(CreateDesc);
		try
		{
			const vk::ImageFormatProperties Properties = Device->GetGpu().getImageFormatProperties(
				ImageInfo.format, ImageInfo.imageType, ImageInfo.tiling, ImageInfo.usage, ImageInfo.flags);
			if (ImageInfo.extent.width > Properties.maxExtent.width
				|| ImageInfo.extent.height > Properties.maxExtent.height
				|| ImageInfo.extent.depth > Properties.maxExtent.depth
				|| ImageInfo.mipLevels > Properties.maxMipLevels
				|| ImageInfo.arrayLayers > Properties.maxArrayLayers
				|| !(Properties.sampleCounts & ImageInfo.samples))
			{
				return false;
			}
			uint64 PayloadSize = 0;
			for (uint32 MipIndex = 0; MipIndex < CreateDesc.NumMips; ++MipIndex)
			{
				const uint32 Width = std::max(1u, static_cast<uint32>(CreateDesc.Extent.x) >> MipIndex);
				const uint32 Height = std::max(1u, static_cast<uint32>(CreateDesc.Extent.y) >> MipIndex);
				const uint32 Depth = bTexture3D
					? std::max(1u, static_cast<uint32>(CreateDesc.Depth) >> MipIndex) : 1u;
				const uint64 SliceSize = GetPixelFormatLayout(CreateDesc.Format, Width, Height).DataSize;
				if (SliceSize > std::numeric_limits<uint64>::max() / Depth) return false;
				const uint64 MipSize = SliceSize * Depth;
				if (MipSize > std::numeric_limits<uint64>::max() - PayloadSize) return false;
				PayloadSize += MipSize;
			}
			if (PayloadSize > std::numeric_limits<uint64>::max() / CreateDesc.ArraySize) return false;
			return PayloadSize * CreateDesc.ArraySize <= Properties.maxResourceSize;
		}
		catch (const vk::SystemError& Exception)
		{
			if (static_cast<vk::Result>(Exception.code().value()) == vk::Result::eErrorFormatNotSupported) return false;
			TerminateVulkanFailure(static_cast<vk::Result>(Exception.code().value()), "Vulkan format query");
		}
	}

	auto FVulkanDynamicRHI::RHICreateSampler(const FRHISamplerDesc& CreateDesc) noexcept -> TRefCountPtr<FRHISampler>
	{
		vk::Result CreationResult;
		TRefCountPtr<FRHISampler> Sampler = new FVulkanSampler(*Device, CreateDesc, CreationResult);
		if (CreationResult != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(CreationResult, "Vulkan sampler creation");
		}
		return Sampler;
	}

	template<class Role>
	TVulkanShaderView<Role>::TVulkanShaderView(FRHICommandListBase& RHICmdList, FVulkanDevice& InDevice, FRHIViewableResource* Resource, const FRHIViewDesc& Desc)
		: Role(Resource, Desc), Device(InDevice)
	{
		const auto& Info = this->GetDesc();
		if (Info.IsBuffer())
		{
			if (Info.Buffer.Type == ERHIBufferViewType::Formatted)
			{
				const auto Properties = Device.GetGpu().getFormatProperties(ToVulkan_PixelFormat(Info.Buffer.Format));
				const auto Feature = Info.IsSRV() ? vk::FormatFeatureFlagBits::eUniformTexelBuffer
					: vk::FormatFeatureFlagBits::eStorageTexelBuffer;
				const auto& Limits = Device.GetGpuProperties().limits;
				if (!(Properties.bufferFeatures & Feature) || Info.Buffer.Offset % Limits.minTexelBufferOffsetAlignment
					|| Info.Buffer.Size / Info.Stride > Limits.maxTexelBufferElements)
					RHITerminateOnFailure("Vulkan texel view", "unsupported format, offset or range");
			}
			BufferView = std::make_unique<FVulkanLinkedView>();
			BufferView->Desc = Info.Buffer;
			auto* Buffer = FVulkanBuffer::Cast(this->GetBuffer());
			// Fixed allocations have no linked state and can be created on independent recorders.
			if (!Buffer->CanRename()) Buffer->LinkView(*BufferView);
			else
			{
				// The command owns the view (and thus the buffer) until replay or discard.
				RHICmdList.EnqueueLambda(FRHICommandListBase::EThreadFence::Enabled,
					[View = TRefCountPtr<TVulkanShaderView>(this)] {
						FVulkanBuffer::Cast(View->GetBuffer())->LinkView(*View->BufferView);
					}, 0);
			}
			return;
		}
		auto* Texture = static_cast<FVulkanTexture*>(this->GetTexture());
		if (Texture->HasExternalBacking()) return;
		const auto Status = Texture->CreateImageView(Info.Texture, ImageView);
		if (Status != vk::Result::eSuccess) TerminateVulkanFailure(Status, "Vulkan shader image view creation");
	}

	template<class Role>
	TVulkanShaderView<Role>::~TVulkanShaderView()
	{
		if (BufferView)
			FVulkanBuffer::Cast(this->GetBuffer())->UnlinkView(*BufferView);
		if (ImageView && !this->GetTexture()->HasExternalBacking())
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::ImageView, ImageView);
	}

	auto FVulkanDynamicRHI::RHICreateShaderResourceView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FShaderResourceViewRHIRef
	{
		return new TVulkanShaderView<FRHIShaderResourceView>(RHICmdList, *Device, Resource, Desc);
	}

	auto FVulkanDynamicRHI::RHICreateUnorderedAccessView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef
	{
		return new TVulkanShaderView<FRHIUnorderedAccessView>(RHICmdList, *Device, Resource, Desc);
	}

	auto FVulkanTexture::GetAttachmentView(const std::optional<FRHITextureSubresourceRange>& Range) -> vk::ImageView
	{
		if (!Range) return DefaultAttachmentView;
		auto Desc = MakeDefaultTextureViewDesc(*this, EnumHasAnyFlags(GetFlags(), ETextureCreateFlags::DepthStencilTargetable)
			? ERHITextureViewUsage::DepthStencilAttachment : ERHITextureViewUsage::ColorAttachment);
		if (Desc.Range == *Range) return DefaultAttachmentView;
		Desc.Range = *Range;
		require(IsTextureViewDescValid(this, Desc));
		std::lock_guard Lock(AttachmentMutex);
		for (const auto& [Key, Handle] : AttachmentViews)
			if (Key == *Range) return Handle;
		vk::ImageView Handle;
		const auto Status = CreateImageView(Desc, Handle);
		if (Status != vk::Result::eSuccess) TerminateVulkanFailure(Status, "Vulkan attachment view creation");
		AttachmentViews.emplace_back(*Range, Handle);
		return Handle;
	}

	auto FVulkanDynamicRHI::UpdateTexture2D(
		FVulkanCommandListContext& Context,
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		const FUpdateTextureRegion2D& UpdateRegion,
		uint32 SourcePitch,
		FByteView SourceData) -> void
	{
		CheckRHIExecutionThread();
		checkf(Texture != nullptr, "RHIUpdateTexture2D requires a texture.");
		checkf(!SourceData.empty(), "RHIUpdateTexture2D requires source data.");
		const FRHITextureDesc TextureDesc = GetTextureUploadDesc(*Texture);
#if DO_CHECK
		const auto ValidationResult = ValidateTexture2DUpdate(TextureDesc, MipIndex, ArraySlice, UpdateRegion, SourcePitch);
		checkf(ValidationResult,
			"Invalid RHI texture upload: {}",
			ToString(ValidationResult.error()));
#endif

		auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture);
		const auto& FormatInfo = GetPixelFormatInfo(VulkanTexture->GetFormat());
		const uint32 BytesPerBlock = FormatInfo.BytesPerBlock;
		const FUpdateTextureRegion3D SourceRegion3D{UpdateRegion.DestX, UpdateRegion.DestY, 0,
			UpdateRegion.SrcX, UpdateRegion.SrcY, 0, UpdateRegion.Width, UpdateRegion.Height, 1};
		const auto Layout = ComputeTextureUploadLayout(VulkanTexture->GetFormat(),
			SourceRegion3D, SourcePitch, 0, SourceData.size());
		requiref(Layout, "Invalid Vulkan upload source: {}", ToString(Layout.error()));
		const uint32 DataSize = Layout->Size;
		const uint64 Alignment = std::max<uint64>({16, BytesPerBlock,
			Device->GetGpuProperties().limits.nonCoherentAtomSize,
			Device->GetGpuProperties().limits.optimalBufferCopyOffsetAlignment});
		FVulkanTransferRange Staging = Context.AcquireUploadRange(DataSize, Alignment);
		FVulkanBuffer* StagingBuffer = Staging.GetBuffer();
		GVulkanMemoryBaselineTracker.RecordUpload(DataSize);
		auto* Mapped = Staging.GetMappedPointer();
		CopyTextureUploadData(*Layout, SourceData, {Mapped, DataSize});
		Staging.Flush();
		Context.RecordValidationAccess({StagingBuffer, Staging.GetOffset(), DataSize}, ERHIAccess::HostWrite);
		const std::array StagingTransition{FRHITransitionInfo{
			StagingBuffer, Staging.GetOffset(), DataSize,
			ERHIAccess::HostWrite, ERHIAccess::TransferRead}};
		Context.GetHighestLevelContext().RHITransition(StagingTransition);

		const std::array CopyRegions{FRHIBufferTextureCopyRegion{
			.BufferOffset = Staging.GetOffset(),
			.TextureAspect = ERHITextureAspect::Color,
			.TextureMip = MipIndex,
			.TextureFirstArrayLayer = ArraySlice,
			.TextureNumArrayLayers = 1,
			.TextureOffset = {static_cast<int32>(UpdateRegion.DestX),
				static_cast<int32>(UpdateRegion.DestY), 0},
			.TextureExtent = {UpdateRegion.Width, UpdateRegion.Height, 1}}};
		Context.GetHighestLevelContext().RHICopyBufferToTexture(StagingBuffer, VulkanTexture, CopyRegions);

		Staging.Retire();
	}

	auto FVulkanDynamicRHI::UpdateTexture3D(
		FVulkanCommandListContext& Context,
		FRHITexture* Texture,
		uint32 MipIndex,
		const FUpdateTextureRegion3D& UpdateRegion,
		uint32 SourceRowPitch,
		uint32 SourceDepthPitch,
		FByteView SourceData) -> void
	{
		CheckRHIExecutionThread();
		checkf(Texture != nullptr, "RHIUpdateTexture3D requires a texture.");
		checkf(!SourceData.empty(), "RHIUpdateTexture3D requires source data.");
		const FRHITextureDesc TextureDesc = GetTextureUploadDesc(*Texture);
#if DO_CHECK
		const auto ValidationResult = ValidateTexture3DUpdate(TextureDesc, MipIndex, UpdateRegion,
			SourceRowPitch, SourceDepthPitch);
		checkf(ValidationResult,
			"Invalid RHI volume texture upload: {}", ToString(ValidationResult.error()));
#endif

		auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture);
		const auto& FormatInfo = GetPixelFormatInfo(VulkanTexture->GetFormat());
		const auto Layout = ComputeTextureUploadLayout(VulkanTexture->GetFormat(),
			UpdateRegion, SourceRowPitch, SourceDepthPitch, SourceData.size());
		requiref(Layout, "Invalid Vulkan volume upload source: {}", ToString(Layout.error()));
		const uint32 DataSize = Layout->Size;
		const uint64 Alignment = std::max<uint64>({16, FormatInfo.BytesPerBlock,
			Device->GetGpuProperties().limits.nonCoherentAtomSize,
			Device->GetGpuProperties().limits.optimalBufferCopyOffsetAlignment});
		FVulkanTransferRange Staging = Context.AcquireUploadRange(DataSize, Alignment);
		FVulkanBuffer* StagingBuffer = Staging.GetBuffer();
		GVulkanMemoryBaselineTracker.RecordUpload(DataSize);
		auto* Mapped = Staging.GetMappedPointer();
		CopyTextureUploadData(*Layout, SourceData, {Mapped, DataSize});
		Staging.Flush();
		Context.RecordValidationAccess({StagingBuffer, Staging.GetOffset(), DataSize}, ERHIAccess::HostWrite);
		const std::array StagingTransition{FRHITransitionInfo{
			StagingBuffer, Staging.GetOffset(), DataSize,
			ERHIAccess::HostWrite, ERHIAccess::TransferRead}};
		Context.GetHighestLevelContext().RHITransition(StagingTransition);

		const std::array CopyRegions{FRHIBufferTextureCopyRegion{
			.BufferOffset = Staging.GetOffset(),
			.TextureAspect = ERHITextureAspect::Color,
			.TextureMip = MipIndex,
			.TextureFirstArrayLayer = 0,
			.TextureNumArrayLayers = 1,
			.TextureOffset = {static_cast<int32>(UpdateRegion.DestX),
				static_cast<int32>(UpdateRegion.DestY), static_cast<int32>(UpdateRegion.DestZ)},
			.TextureExtent = {UpdateRegion.Width, UpdateRegion.Height, UpdateRegion.Depth}}};
		Context.GetHighestLevelContext().RHICopyBufferToTexture(StagingBuffer, VulkanTexture, CopyRegions);
		Staging.Retire();
	}

	auto FVulkanDynamicRHI::ReadTexture2D(
		FVulkanCommandListContext& Context,
		FRHITexture* Texture,
		uint32 MipIndex,
		uint32 ArraySlice,
		FByteBuffer& OutData,
		std::shared_ptr<RHIPrivate::FReadbackState> AsyncRequest
	) -> bool
	{
		CheckRHIExecutionThread();
		OutData.clear();
		if (Texture == nullptr || MipIndex >= Texture->GetNumMips() || ArraySlice >= Texture->GetArraySize()
			|| Texture->GetNumSamples() != 1)
		{
			DURIN_ERROR("Failed to read Vulkan texture: invalid texture or subresource.");
			return false;
		}

		auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture);
		if (!EnumHasAnyFlags(VulkanTexture->CreateFlags, ETextureCreateFlags::CPUReadback))
		{
			DURIN_ERROR("Failed to read Vulkan texture: texture was not created with CPUReadback.");
			return false;
		}

		const FPixelFormatInfo& FormatInfo = GetPixelFormatInfo(Texture->GetFormat());
		if (FormatInfo.BlockSize == 0 || FormatInfo.BytesPerBlock == 0
			|| FormatInfo.bHasDepth || FormatInfo.bHasStencil)
		{
			DURIN_ERROR("Failed to read Vulkan texture: only color formats with a defined block layout are supported.");
			return false;
		}

		const uint32 Width = std::max(1u, Texture->GetSizeX() >> MipIndex);
		const uint32 Height = std::max(1u, Texture->GetSizeY() >> MipIndex);
		const FPixelFormatLayout Layout = GetPixelFormatLayout(Texture->GetFormat(), Width, Height);
		if (Layout.DataSize == 0 || Layout.DataSize > std::numeric_limits<uint32>::max())
		{
			DURIN_ERROR("Failed to read Vulkan texture: subresource size is unsupported.");
			return false;
		}

		const FRHITextureSubresourceRange TransitionRange{
			ERHITextureAspect::Color, MipIndex, 1, ArraySlice, 1};
		const ERHIAccess OldAccess = VulkanTexture->GetTrackedAccess().Access;
		if (OldAccess == ERHIAccess::None || OldAccess == ERHIAccess::Discard)
		{
			DURIN_ERROR("Failed to read Vulkan texture: subresource contents are undefined.");
			return false;
		}
		const uint64 Alignment = std::max<uint64>({16, FormatInfo.BytesPerBlock,
			Device->GetGpuProperties().limits.nonCoherentAtomSize,
			Device->GetGpuProperties().limits.optimalBufferCopyOffsetAlignment});
		FVulkanTransferRange Readback = AsyncRequest
			? Context.TryAcquireReadbackRange(Layout.DataSize, Alignment, AsyncRequest->IsSnapshot())
			: Context.AcquireSynchronousReadbackRange(Layout.DataSize, Alignment);
		if (!Readback) return false;
		FVulkanBuffer* ReadbackBuffer = Readback.GetBuffer();
		GVulkanMemoryBaselineTracker.RecordReadback(Layout.DataSize);

		const std::array PreCopyTransition{FRHITransitionInfo{
			VulkanTexture, TransitionRange, OldAccess, ERHIAccess::TransferRead}};
		if (OldAccess != ERHIAccess::TransferRead) Context.GetHighestLevelContext().RHITransition(PreCopyTransition);
		const std::array ReadbackTransition{FRHITransitionInfo{
			ReadbackBuffer, Readback.GetOffset(), Layout.DataSize,
			ERHIAccess::Discard, ERHIAccess::TransferWrite}};
		Context.GetHighestLevelContext().RHITransition(ReadbackTransition);
		const std::array CopyRegions{FRHIBufferTextureCopyRegion{
			.BufferOffset = Readback.GetOffset(),
			.TextureAspect = ERHITextureAspect::Color,
			.TextureMip = MipIndex,
			.TextureFirstArrayLayer = ArraySlice,
			.TextureNumArrayLayers = 1,
			.TextureExtent = {Width, Height, 1}}};
		Context.GetHighestLevelContext().RHICopyTextureToBuffer(VulkanTexture, ReadbackBuffer, CopyRegions);

		const std::array PostCopyTransition{FRHITransitionInfo{
			VulkanTexture, TransitionRange, ERHIAccess::TransferRead, OldAccess}};
		if (OldAccess != ERHIAccess::TransferRead) Context.GetHighestLevelContext().RHITransition(PostCopyTransition);
		const std::array HostTransition{FRHITransitionInfo{
			ReadbackBuffer, Readback.GetOffset(), Layout.DataSize,
			ERHIAccess::TransferWrite, ERHIAccess::HostRead}};
		Context.GetHighestLevelContext().RHITransition(HostTransition);

		Device->GetSubmissionCoordinator().SubmitPendingContexts(&Context);
		if (AsyncRequest)
		{
			Context.RetainReadback(std::move(Readback), std::move(AsyncRequest));
			return true;
		}
		FRHIRetirementPrerequisites ReadbackUses;
		require(ReadbackUses.Add(Readback.GetSyncPoint()));
		Device->WaitForUses(ReadbackUses);
		Readback.Invalidate();
		const auto* MappedData = Readback.GetMappedPointer();
		if (MappedData == nullptr)
		{
			DURIN_ERROR("Failed to read Vulkan texture: readback allocation is not mapped.");
			return false;
		}
		const auto* MappedBytes = reinterpret_cast<const std::byte*>(MappedData);
		OutData.assign(MappedBytes, MappedBytes + Layout.DataSize);
		Readback.Retire();
		Device->GetReadbackArena().ReclaimCompleted();
		return true;
	}
} // namespace Durin::VulkanRHI
