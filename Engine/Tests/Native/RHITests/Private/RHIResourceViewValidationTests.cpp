#include "RHICommandList.h"
#include "RHIResources.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHIRenderPass.h"

#include <gtest/gtest.h>

namespace Durin
{
	TEST(FRHIResourceViewValidationTests, ResolveChecksTheSelectedDestinationAndRejectsOverlaps)
	{
		auto Source = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Source", 8, 8,
			EPixelFormat::RGBA8_UNORM).SetNumSamples(4).SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Destination = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Destination")
			.SetExtent(16).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ResolveTargetable));
		FRHIRenderPassInfo Info;
		auto& Layout = Info.RenderTargetLayout;
		Layout.NumColorRenderTargets = 1;
		auto& Color = Layout.ColorAttachments[0];
		Color.RenderTarget.Format = Color.ResolveTarget.Format = Source->GetFormat();
		Color.RenderTarget.NumSamples = 4;
		Color.bHasResolveTarget = true;
		Info.ColorRenderTargets[0] = Source;
		EXPECT_FALSE(ResolveRenderPassAttachments(Info));
		Info.ColorResolveTargets[0] = Destination;
		EXPECT_FALSE(ResolveRenderPassAttachments(Info));
		Info.ColorResolveTargetRanges[0] = FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 1, 1, 1};
		auto Pass = ResolveRenderPassAttachments(Info);
		ASSERT_TRUE(Pass);
		ASSERT_EQ(Pass->Count, 2u);
		EXPECT_EQ(Pass->Views()[1].Role, ERHIAttachmentRole::Resolve);
		EXPECT_EQ(Pass->Views()[1].Range, *Info.ColorResolveTargetRanges[0]);
		Info.ColorResolveTargetRanges[0]->FirstArrayLayer = 2;
		EXPECT_FALSE(ResolveRenderPassAttachments(Info));
		Info.ColorResolveTargetRanges[0]->FirstArrayLayer = 1;
		Layout.NumColorRenderTargets = 2;
		Layout.ColorAttachments[1].RenderTarget = Color.RenderTarget;
		Info.ColorRenderTargets[1] = Source;
		EXPECT_FALSE(ResolveRenderPassAttachments(Info));
	}

	TEST(FRHIResourceViewValidationTests, TypedBufferViewsShareParentAndRejectInvalidRequests)
	{
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Shared", 64, 8,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		auto Read = FRHIViewDesc::CreateBufferSRV();
		auto Write = FRHIViewDesc::CreateBufferUAV().SetOffsetInBytes(16).SetNumElements(6);
		auto SRV = MakeRefCount<FRHIShaderResourceView>(Buffer.GetReference(), Read);
		auto UAV = MakeRefCount<FRHIUnorderedAccessView>(Buffer.GetReference(), Write);
		EXPECT_EQ(Buffer->GetRefCount(), 3u);
		EXPECT_EQ(SRV->GetResourceType(), ERHIResourceType::ShaderResourceView);
		EXPECT_EQ(UAV->GetResourceType(), ERHIResourceType::UnorderedAccessView);
		EXPECT_EQ(SRV->GetBuffer(), UAV->GetBuffer());
		EXPECT_EQ(UAV->GetDesc().Buffer.Size, 48u);
		EXPECT_EQ(UAV->GetDesc().Stride, 8u);
		EXPECT_FALSE(SRV->GetBindlessHandle());
		EXPECT_FALSE(Read.GetViewInfo(nullptr));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(Read.SetOffsetInBytes(8).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(Write.SetNumElements(UINT64_MAX).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(Write.SetNumElements(0).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(Write.SetNumElements(1).SetStride(4).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(FRHIViewDesc::CreateBufferUAV().SetAppendBuffer(true).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(FRHIViewDesc::CreateBufferUAV().SetAtomicCounter(true).GetViewInfo(Buffer.GetReference()));
		EXPECT_FALSE(FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::AccelerationStructure)
			.GetViewInfo(Buffer.GetReference()));
		FRHIBuffer Input(FRHIBufferCreateDesc::Create("ReadOnly", 64, 8, EBufferUsageFlags::StructuredBuffer));
		EXPECT_FALSE(FRHIViewDesc::CreateBufferUAV().GetViewInfo(&Input));
		Buffer = nullptr;
		EXPECT_EQ(UAV->GetBuffer()->GetSize(), 64u);
	}

	TEST(FRHIResourceViewValidationTests, FormattedRangesUseTexelSizeForBothRoles)
	{
		FRHIBuffer Buffer(FRHIBufferCreateDesc::Create("Texels", 64, 0,
			EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess));
		for (auto View : {FRHIViewDesc::CreateBufferSRV(), FRHIViewDesc::CreateBufferUAV()})
		{
			SCOPED_TRACE(View.IsSRV());
			View.SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(EPixelFormat::RGBA16_FLOAT)
				.SetOffsetInBytes(16).SetNumElements(6);
			const auto Info = View.GetViewInfo(&Buffer);
			ASSERT_TRUE(Info);
			EXPECT_EQ(Info->Stride, 8u);
			EXPECT_EQ(Info->Buffer.Offset, 16u);
			EXPECT_EQ(Info->Buffer.Size, 48u);
			EXPECT_FALSE(View.SetOffsetInBytes(12).GetViewInfo(&Buffer));
			EXPECT_FALSE(View.SetOffsetInBytes(24).GetViewInfo(&Buffer));
			EXPECT_FALSE(View.SetOffsetInBytes(16).SetStride(4).GetViewInfo(&Buffer));
		}
	}

	TEST(FRHIResourceViewValidationTests, TypedViewOwnershipEndsOnDeferredDeletion)
	{
		auto Parent = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Raw", 32, 0,
			EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::UnorderedAccess));
		const auto Raw = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Raw);
		auto View = MakeRefCount<FRHIShaderResourceView>(Parent, Raw);
		EXPECT_EQ(View->GetDesc().Stride, 4u);
		EXPECT_EQ(Parent->GetRefCount(), 2u);
		EXPECT_DEATH_IF_SUPPORTED((void)MakeRefCount<FRHIUnorderedAccessView>(Parent, Raw), "incorrect view role");
		EXPECT_DEATH_IF_SUPPORTED((void)View->GetTexture(), "");
		View = nullptr;
		std::vector<FRHIResource*> Pending;
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
		EXPECT_EQ(Parent->GetRefCount(), 1u);
	}

	TEST(FRHIResourceViewValidationTests, ShaderTexturePreflightRejectsUnsupportedInterpretations)
	{
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("MS", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetNumSamples(4).SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
		EXPECT_TRUE(FRHIViewDesc::CreateTextureSRV().GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureUAV().GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().SetDisableSRGB(true).GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().SetFormat(EPixelFormat::R32_FLOAT).GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().SetPlane(ERHITextureAspect::Depth | ERHITextureAspect::Stencil)
			.GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().SetMipRange(0, 0).GetViewInfo(Texture));
		EXPECT_FALSE(FRHIViewDesc::CreateTextureSRV().SetArrayRange(0, 0).GetViewInfo(Texture));
	}

	TEST(FRHIResourceViewValidationTests, ShaderCacheKeysIncludeRoleParentAndResolvedRange)
	{
		const auto Desc = FRHITextureCreateDesc::Create2D("Cached", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage);
		auto A = MakeRefCount<FRHITexture>(Desc);
		auto B = MakeRefCount<FRHITexture>(Desc);
		FRHITextureViewCache Cache;
		const auto Read = FRHIViewDesc::CreateTextureSRV().SetMipLevel(0);
		const auto Write = FRHIViewDesc::CreateTextureUAV();
		FRHICommandList Commands;
		const auto View = Cache.GetOrCreateShaderView(Commands, A, Read);
		ASSERT_TRUE(View);
		EXPECT_EQ(View.GetReference(), Cache.GetOrCreateShaderView(Commands, A,
			FRHIViewDesc::CreateTextureSRV().SetMipRange(0, 1).SetArrayRange(0, 1)).GetReference());
		EXPECT_NE(View.GetReference(), Cache.GetOrCreateShaderView(Commands, B, Read).GetReference());
		EXPECT_NE(View.GetReference(), Cache.GetOrCreateShaderView(Commands, A, Write).GetReference());
		EXPECT_NE(View.GetReference(), Cache.GetOrCreateShaderView(Commands, A, FRHIViewDesc::CreateTextureSRV().SetMipLevel(1)).GetReference());
	}

	TEST(FRHIResourceViewValidationTests, TypedTextureViewsResolvePhysicalLayersAndSingleStorageMip)
	{
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::CreateCubeArray("Cubes")
			.SetExtent(16, 16).SetFormat(EPixelFormat::RGBA8_UNORM).SetArraySize(12).SetNumMips(4)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
		auto Read = FRHIViewDesc::CreateTextureSRV().SetArrayRange(1, 1);
		auto Write = FRHIViewDesc::CreateTextureUAV().SetDimension(ERHITextureViewDimension::Texture2D).SetArrayRange(7, 1);
		auto SRV = MakeRefCount<FRHIShaderResourceView>(Texture.GetReference(), Read);
		auto UAV = MakeRefCount<FRHIUnorderedAccessView>(Texture.GetReference(), Write);
		EXPECT_EQ(SRV->GetTexture(), UAV->GetTexture());
		EXPECT_EQ(SRV->GetDesc().Texture.Range.FirstArrayLayer, 6u);
		EXPECT_EQ(SRV->GetDesc().Texture.Range.NumArrayLayers, 6u);
		EXPECT_EQ(SRV->GetDesc().Texture.Range.NumMips, 4u);
		EXPECT_EQ(UAV->GetDesc().Texture.Range.FirstArrayLayer, 7u);
		const auto Faces = FRHIViewDesc::CreateTextureUAV().SetMipLevel(2).SetArrayRange(6, 6).GetViewInfo(Texture.GetReference());
		ASSERT_TRUE(Faces);
		EXPECT_EQ(Faces->Texture.Dimension, ERHITextureViewDimension::Texture2DArray);
		EXPECT_EQ(Faces->Texture.Range, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 2, 1, 6, 6}));
		const auto SingleCube = Read.SetDimension(ERHITextureViewDimension::TextureCube).GetViewInfo(Texture.GetReference());
		ASSERT_TRUE(SingleCube);
		EXPECT_EQ(SingleCube->Texture.Range, SRV->GetDesc().Texture.Range);
		EXPECT_EQ(UAV->GetDesc().Texture.Range.NumMips, 1u);
		EXPECT_FALSE(Read.SetArrayRange(UINT32_MAX, 1).GetViewInfo(Texture.GetReference()));
		EXPECT_FALSE(Write.SetMipRange(0, 2).GetViewInfo(Texture.GetReference()));
		EXPECT_FALSE(Write.SetMipLevel(4).GetViewInfo(Texture.GetReference()));
		EXPECT_FALSE(Write.SetMipLevel(1).SetArrayRange(1, 2).GetViewInfo(Texture.GetReference()));
	}

	TEST(FRHIResourceViewValidationTests, StorageMipDistinguishesVolumeDepthFromArrayLayers)
	{
		constexpr auto Flags = ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource;
		FRHITexture Volume(FRHITextureCreateDesc::Create3D("Volume").SetExtent(8).SetDepth(4)
			.SetNumMips(3).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(Flags));
		FRHITexture Array(FRHITextureCreateDesc::Create2DArray("Layers").SetExtent(8).SetArraySize(4)
			.SetNumMips(3).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(Flags));
		auto Write = FRHIViewDesc::CreateTextureUAV().SetMipLevel(1);
		const auto Mip = Write.GetViewInfo(&Volume);
		ASSERT_TRUE(Mip);
		EXPECT_EQ(Mip->Texture.Dimension, ERHITextureViewDimension::Texture3D);
		EXPECT_EQ(Mip->Texture.Range, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 1, 0, 1}));
		const auto Layers = Write.SetArrayRange(1, 2).GetViewInfo(&Array);
		ASSERT_TRUE(Layers);
		EXPECT_EQ(Layers->Texture.Dimension, ERHITextureViewDimension::Texture2DArray);
		EXPECT_EQ(Layers->Texture.Range, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 1, 1, 2}));
		Write.SetArrayRange(3, 1).SetDimension(ERHITextureViewDimension::Texture2D);
		EXPECT_FALSE(Write.GetViewInfo(&Volume));
		const auto Layer = Write.GetViewInfo(&Array);
		ASSERT_TRUE(Layer);
		EXPECT_EQ(Layer->Texture.Range, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 1, 3, 1}));
	}

	TEST(FRHIResourceViewValidationTests, ByteAddressBuffersUseNativeIdentityAndAlignedViews)
	{
		FRHIBuffer Buffer(FRHIBufferCreateDesc::Create("ByteAddress", 32, 4,
			EBufferUsageFlags::ByteAddressBuffer | EBufferUsageFlags::ShaderResource
			| EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy
			| EBufferUsageFlags::DrawIndirect));
		EXPECT_EQ(Buffer.GetResourceType(), ERHIResourceType::Buffer);
		EXPECT_FALSE(IsUniformBufferResource(&Buffer));
		EXPECT_TRUE(ValidateBufferViewDesc(&Buffer, {4, 12, ERHIBufferViewType::ByteAddressStorage}));
		EXPECT_FALSE(ValidateBufferViewDesc(&Buffer, {2, 12, ERHIBufferViewType::ByteAddressStorage}));
		EXPECT_FALSE(ValidateBufferViewDesc(&Buffer, {4, 6, ERHIBufferViewType::ByteAddressStorage}));
		EXPECT_FALSE(ValidateBufferViewDesc(&Buffer, {28, 8, ERHIBufferViewType::ByteAddressStorage}));
		EXPECT_FALSE(ValidateBufferViewDesc(&Buffer, {0, 16, ERHIBufferViewType::StructuredStorage}));
		EXPECT_TRUE(ValidateIndirectArgumentBuffer(&Buffer, 0, sizeof(FRHIDrawIndirectArguments), true));
	}

	TEST(FRHIResourceViewValidationTests, TextureViewExtentUsesSelectedMip)
	{
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"MipExtent", 16, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(5)
			.SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Desc = MakeDefaultTextureViewDesc(*Texture, ERHITextureViewUsage::ColorAttachment);
		Desc.Range.FirstMip = 2;
		Desc.Range.NumMips = 1;
		EXPECT_EQ(GetAttachmentExtent(Texture, Desc.Range), FIntPoint(4, 2));
		Desc.Range.FirstMip = 4;
		EXPECT_EQ(GetAttachmentExtent(Texture, Desc.Range), FIntPoint(1, 1));
	}

	TEST(FRHIResourceViewValidationTests, ConcurrentFinalReleaseDefersParentsToDeletionOwner)
	{
		const auto Owner = std::this_thread::get_id();
		uint32 Destroyed = 0;
		class FTrackedResource : public FRHIResource
		{
		public:
			FTrackedResource(std::thread::id InOwner, uint32& InDestroyed,
				TRefCountPtr<FRHIResource> InParent = {})
				: FRHIResource(ERHIResourceType::PipelineState), Owner(InOwner),
				Destroyed(InDestroyed), Parent(std::move(InParent)) {}
			~FTrackedResource() override
			{
				EXPECT_EQ(std::this_thread::get_id(), Owner);
				++Destroyed;
			}
		private:
			std::thread::id Owner;
			uint32& Destroyed;
			TRefCountPtr<FRHIResource> Parent;
		};
		std::vector<FRHIResource*> Pending;
		while (FRHIResource::GetNumPendingDeletes())
		{
			FRHIResource::GatherResourcesToDelete(Pending);
			FRHIResource::DeleteResources(Pending);
			Pending.clear();
		}
		std::array<TRefCountPtr<FRHIResource>, 256> Children;
		for (auto& Child : Children)
		{
			auto Parent = MakeRefCount<FTrackedResource>(Owner, Destroyed);
			Child = MakeRefCount<FTrackedResource>(Owner, Destroyed, Parent);
		}
		{
			std::array<std::jthread, 4> Workers;
			for (size_t Worker = 0; Worker < Workers.size(); ++Worker)
				Workers[Worker] = std::jthread([&, Worker] {
					for (size_t Index = Worker; Index < Children.size(); Index += Workers.size())
						Children[Index] = nullptr;
				});
		}
		EXPECT_EQ(Destroyed, 0u);
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), Children.size());
		FRHIResource::GatherResourcesToDelete(Pending);
		EXPECT_EQ(Pending.size(), Children.size());
		FRHIResource::DeleteResources(Pending);
		EXPECT_EQ(Destroyed, Children.size());
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), Children.size());
		Pending.clear();
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
		EXPECT_EQ(Destroyed, Children.size() * 2);
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), 0u);
	}

	TEST(FRHIResourceViewValidationTests, ValidatesBufferRangesKindsAndDefaults)
	{
		FRHIBuffer Uniform(FRHIBufferCreateDesc::Create(
			"Uniform", 256, 16, EBufferUsageFlags::UniformBuffer));
		const FRHIBufferViewDesc Default = MakeDefaultBufferViewDesc(
			Uniform, ERHIBufferViewType::Uniform);
		EXPECT_EQ(Default, (FRHIBufferViewDesc{0, 256, ERHIBufferViewType::Uniform, EPixelFormat::Unknown}));
		const auto BufferViewDescResult = ValidateBufferViewDesc(&Uniform, Default);
		EXPECT_TRUE(BufferViewDescResult) << ToString(BufferViewDescResult.error());

		FRHIBufferViewDesc Invalid = Default;
		Invalid.Size = 0;
		const auto BufferViewDescResult2 = ValidateBufferViewDesc(&Uniform, Invalid);
		ASSERT_FALSE(BufferViewDescResult2);
		Invalid = Default;
		Invalid.Offset = 16;
		Invalid.Size = 256;
		const auto BufferViewDescResult3 = ValidateBufferViewDesc(&Uniform, Invalid);
		ASSERT_FALSE(BufferViewDescResult3);
		Invalid = Default;
		Invalid.Offset = 1;
		Invalid.Size = 16;
		const auto BufferViewDescResult4 = ValidateBufferViewDesc(&Uniform, Invalid);
		ASSERT_FALSE(BufferViewDescResult4);

		FRHIBuffer Structured(FRHIBufferCreateDesc::Create(
			"Structured", 96, 12, EBufferUsageFlags::StructuredBuffer));
		const auto BufferViewDescResult5 = ValidateBufferViewDesc(&Structured,
			{12, 36, ERHIBufferViewType::StructuredStorage, EPixelFormat::Unknown});
		EXPECT_TRUE(BufferViewDescResult5) << ToString(BufferViewDescResult5.error());
		const auto BufferViewDescResult6 = ValidateBufferViewDesc(&Structured,
			{4, 36, ERHIBufferViewType::StructuredStorage, EPixelFormat::Unknown});
		ASSERT_FALSE(BufferViewDescResult6);

		FRHIBuffer Formatted(FRHIBufferCreateDesc::Create(
			"Formatted", 64, 0, EBufferUsageFlags::FormattedBuffer));
		const auto BufferViewDescResult7 = ValidateBufferViewDesc(&Formatted,
			{4, 16, ERHIBufferViewType::Formatted, EPixelFormat::R32_FLOAT});
		EXPECT_TRUE(BufferViewDescResult7) << ToString(BufferViewDescResult7.error());
		const auto BufferViewDescResult8 = ValidateBufferViewDesc(&Formatted,
			{0, 16, ERHIBufferViewType::Formatted, EPixelFormat::BC1_UNORM});
		ASSERT_FALSE(BufferViewDescResult8);
	}

	TEST(FRHIResourceViewValidationTests, ValidatesTextureUsageDimensionAndSubresources)
	{
		FRHITexture Texture(FRHITextureCreateDesc::Create2D(
			"Sampled", 64, 32, EPixelFormat::RGBA8_UNORM)
			.SetNumMips(4)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy));
		const FRHITextureViewDesc Default = MakeDefaultTextureViewDesc(
			Texture, ERHITextureViewUsage::Sampled);
		EXPECT_EQ(Default.Range, (FRHITextureSubresourceRange{
			ERHITextureAspect::Color, 0, 4, 0, 1}));
		const auto TextureViewDescResult = ValidateTextureViewDesc(&Texture, Default);
		EXPECT_TRUE(TextureViewDescResult) << ToString(TextureViewDescResult.error());

		FRHITextureViewDesc Invalid = Default;
		Invalid.Format = EPixelFormat::BGRA8_UNORM;
		const auto TextureViewDescResult2 = ValidateTextureViewDesc(&Texture, Invalid);
		ASSERT_FALSE(TextureViewDescResult2);
		Invalid = Default;
		Invalid.Range.NumMips = 0;
		const auto TextureViewDescResult3 = ValidateTextureViewDesc(&Texture, Invalid);
		ASSERT_FALSE(TextureViewDescResult3);
		Invalid = Default;
		Invalid.Range.Aspects = ERHITextureAspect::Depth;
		const auto TextureViewDescResult4 = ValidateTextureViewDesc(&Texture, Invalid);
		ASSERT_FALSE(TextureViewDescResult4);

		FRHITexture Cube(FRHITextureCreateDesc::CreateCube("Cube")
			.SetExtent(16)
			.SetNumMips(2)
			.SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		const FRHITextureViewDesc CubeDefault = MakeDefaultTextureViewDesc(
			Cube, ERHITextureViewUsage::Sampled);
		EXPECT_EQ(CubeDefault.Dimension, ERHITextureViewDimension::TextureCube);
		const auto TextureViewDescResult5 = ValidateTextureViewDesc(&Cube, CubeDefault);
		EXPECT_TRUE(TextureViewDescResult5) << ToString(TextureViewDescResult5.error());
		FRHITextureViewDesc Face = CubeDefault;
		Face.Dimension = ERHITextureViewDimension::Texture2D;
		Face.Range.FirstArrayLayer = 5;
		Face.Range.NumArrayLayers = 1;
		const auto TextureViewDescResult6 = ValidateTextureViewDesc(&Cube, Face);
		EXPECT_TRUE(TextureViewDescResult6) << ToString(TextureViewDescResult6.error());

		FRHITexture CubeArray(FRHITextureCreateDesc::CreateCubeArray("CubeArray")
			.SetExtent(16).SetArraySize(12).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::SourceCopy));
		FRHITextureViewDesc Cubes = MakeDefaultTextureViewDesc(
			CubeArray, ERHITextureViewUsage::TransferSource);
		EXPECT_EQ(Cubes.Dimension, ERHITextureViewDimension::TextureCubeArray);
		EXPECT_TRUE(ValidateTextureViewDesc(&CubeArray, Cubes));
		Cubes.Range.FirstArrayLayer = 6;
		Cubes.Range.NumArrayLayers = 6;
		EXPECT_TRUE(ValidateTextureViewDesc(&CubeArray, Cubes));
		Cubes.Range.FirstArrayLayer = 5;
		EXPECT_EQ(ValidateTextureViewDesc(&CubeArray, Cubes).error(),
			ERHITextureViewError::InvalidCubeRange);
		Cubes.Dimension = ERHITextureViewDimension::Texture2D;
		Cubes.Range.NumArrayLayers = 1;
		EXPECT_TRUE(ValidateTextureViewDesc(&CubeArray, Cubes));
	}

	TEST(FRHIResourceViewValidationTests, RetainsParentResources)
	{
		TRefCountPtr<FRHIBuffer> Buffer = new FRHIBuffer(FRHIBufferCreateDesc::Create(
			"Lifetime", 64, 16, EBufferUsageFlags::UniformBuffer));
		FRHIBuffer* Parent = Buffer.GetReference();
		TRefCountPtr<FRHIUniformBufferView> View = new FRHIUniformBufferView(
			Parent, MakeDefaultBufferViewDesc(*Parent, ERHIBufferViewType::Uniform));
		EXPECT_EQ(Parent->GetRefCount(), 2u);
		Buffer = nullptr;
		EXPECT_EQ(Parent->GetRefCount(), 1u);
		EXPECT_EQ(View->GetBuffer(), Parent);
		View = nullptr;

		std::vector<FRHIResource*> Pending;
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
		Pending.clear();
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
	}

	TEST(FRHIResourceViewValidationTests,
		ValidatesDirectionalShadowDepthAttachmentAndSampledViews)
	{
		FRHITexture Shadow(FRHITextureCreateDesc::Create2DArray(
			"DirectionalShadowArray")
			.SetExtent(2048, 2048)
			.SetArraySize(3)
			.SetFormat(EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable
				| ETextureCreateFlags::ShaderResource));
		const FRHITextureViewDesc Sampled = MakeDefaultTextureViewDesc(
			Shadow, ERHITextureViewUsage::Sampled);
		EXPECT_EQ(Sampled.Range, (FRHITextureSubresourceRange{
			ERHITextureAspect::Depth, 0, 1, 0, 3}));
		EXPECT_EQ(Sampled.Dimension, ERHITextureViewDimension::Texture2DArray);
		const auto TextureViewDescResult = ValidateTextureViewDesc(&Shadow, Sampled);
		EXPECT_TRUE(TextureViewDescResult) << ToString(TextureViewDescResult.error());
		for (uint32 Layer = 0; Layer < 3; ++Layer)
		{
			FRHITextureViewDesc Attachment = MakeDefaultTextureViewDesc(
				Shadow, ERHITextureViewUsage::DepthStencilAttachment);
			Attachment.Dimension = ERHITextureViewDimension::Texture2D;
			Attachment.Range.FirstArrayLayer = Layer;
			Attachment.Range.NumArrayLayers = 1;
			EXPECT_EQ(Attachment.Range, (FRHITextureSubresourceRange{
				ERHITextureAspect::Depth, 0, 1, Layer, 1}));
			const auto TextureViewDescResult2 = ValidateTextureViewDesc(&Shadow, Attachment);
			EXPECT_TRUE(TextureViewDescResult2) << ToString(TextureViewDescResult2.error());
		}

		FRHITexture SampleOnly(FRHITextureCreateDesc::Create2D(
			"SampleOnlyDepth", 16, 16, EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		const auto TextureViewDescResult3 = ValidateTextureViewDesc(
			&SampleOnly,
			MakeDefaultTextureViewDesc(
				SampleOnly, ERHITextureViewUsage::DepthStencilAttachment));
		ASSERT_FALSE(TextureViewDescResult3);
	}
} // namespace Durin
