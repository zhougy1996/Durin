#include "MetalResourceDescriptors.h"
#include "MetalAutoreleasePool.h"

namespace Durin
{
	namespace
	{
		auto ToMetalAddressMode(ESamplerAddressMode Mode)
			-> std::optional<MTL::SamplerAddressMode>
		{
			switch (Mode)
			{
			case ESamplerAddressMode::Repeat: return MTL::SamplerAddressModeRepeat;
			case ESamplerAddressMode::MirroredRepeat: return MTL::SamplerAddressModeMirrorRepeat;
			case ESamplerAddressMode::ClampToEdge: return MTL::SamplerAddressModeClampToEdge;
			case ESamplerAddressMode::ClampToBorder: return MTL::SamplerAddressModeClampToBorderColor;
			}
			return std::nullopt;
		}

		auto ToMetalSamplerCompare(ESamplerCompareOp Op)
			-> std::optional<MTL::CompareFunction>
		{
			switch (Op)
			{
			case ESamplerCompareOp::Never: return MTL::CompareFunctionNever;
			case ESamplerCompareOp::Less: return MTL::CompareFunctionLess;
			case ESamplerCompareOp::Equal: return MTL::CompareFunctionEqual;
			case ESamplerCompareOp::LessOrEqual: return MTL::CompareFunctionLessEqual;
			case ESamplerCompareOp::Greater: return MTL::CompareFunctionGreater;
			case ESamplerCompareOp::NotEqual: return MTL::CompareFunctionNotEqual;
			case ESamplerCompareOp::GreaterOrEqual: return MTL::CompareFunctionGreaterEqual;
			case ESamplerCompareOp::Always: return MTL::CompareFunctionAlways;
			}
			return std::nullopt;
		}
	}

	auto MakeMetalTextureDescriptor(const FMetalTexturePlan& Plan)
		-> NS::SharedPtr<MTL::TextureDescriptor>
	{
		const FMetalAutoreleasePool Pool;
		auto Native = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
		if (!Native) return {};
		Native->setPixelFormat(Plan.Format);
		Native->setTextureType(Plan.Type);
		Native->setWidth(Plan.Width);
		Native->setHeight(Plan.Height);
		Native->setDepth(Plan.Depth);
		Native->setArrayLength(Plan.ArrayLength);
		Native->setMipmapLevelCount(Plan.Mips);
		Native->setSampleCount(Plan.Samples);
		Native->setStorageMode(MTL::StorageModePrivate);
		Native->setUsage(Plan.Usage);
		return Native;
	}

	auto MakeMetalSamplerDescriptor(const FRHISamplerDesc& Desc)
		-> NS::SharedPtr<MTL::SamplerDescriptor>
	{
		const FMetalAutoreleasePool Pool;
		if (!std::isfinite(Desc.MinLod) || !std::isfinite(Desc.MaxLod)
			|| Desc.MinLod < 0.0f || Desc.MaxLod < Desc.MinLod
			|| !std::isfinite(Desc.MipLodBias) || Desc.MipLodBias < -16.0f
			|| Desc.MipLodBias > 15.999f || Desc.bUnnormalizedCoordinates
			|| (Desc.MinFilter != ESamplerFilter::Nearest
				&& Desc.MinFilter != ESamplerFilter::Linear)
			|| (Desc.MagFilter != ESamplerFilter::Nearest
				&& Desc.MagFilter != ESamplerFilter::Linear)
			|| (Desc.MipmapMode != ESamplerMipmapMode::Nearest
				&& Desc.MipmapMode != ESamplerMipmapMode::Linear)
			|| !std::isfinite(Desc.MaxAnisotropy)
			|| (Desc.bEnableAnisotropy && (Desc.MaxAnisotropy < 1.0f
				|| Desc.MaxAnisotropy > 16.0f
				|| std::floor(Desc.MaxAnisotropy) != Desc.MaxAnisotropy)))
			return {};
		const auto U = ToMetalAddressMode(Desc.AddressU);
		const auto V = ToMetalAddressMode(Desc.AddressV);
		const auto W = ToMetalAddressMode(Desc.AddressW);
		const auto Compare = ToMetalSamplerCompare(Desc.CompareOp);
		if (!U || !V || !W || !Compare) return {};
		auto Native = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
		if (!Native) return {};
		Native->setMinFilter(Desc.MinFilter == ESamplerFilter::Linear
			? MTL::SamplerMinMagFilterLinear : MTL::SamplerMinMagFilterNearest);
		Native->setMagFilter(Desc.MagFilter == ESamplerFilter::Linear
			? MTL::SamplerMinMagFilterLinear : MTL::SamplerMinMagFilterNearest);
		Native->setMipFilter(Desc.MipmapMode == ESamplerMipmapMode::Linear
			? MTL::SamplerMipFilterLinear : MTL::SamplerMipFilterNearest);
		Native->setSAddressMode(*U);
		Native->setTAddressMode(*V);
		Native->setRAddressMode(*W);
		Native->setMaxAnisotropy(Desc.bEnableAnisotropy
			? static_cast<NS::UInteger>(Desc.MaxAnisotropy) : 1);
		Native->setLodMinClamp(Desc.MinLod);
		Native->setLodMaxClamp(Desc.MaxLod);
		Native->setLodBias(Desc.MipLodBias);
		Native->setCompareFunction(Desc.bEnableCompare ? *Compare : MTL::CompareFunctionNever);
		switch (Desc.BorderColor)
		{
		case ESamplerBorderColor::FloatTransparentBlack:
		case ESamplerBorderColor::IntTransparentBlack:
			Native->setBorderColor(MTL::SamplerBorderColorTransparentBlack); break;
		case ESamplerBorderColor::FloatOpaqueBlack:
		case ESamplerBorderColor::IntOpaqueBlack:
			Native->setBorderColor(MTL::SamplerBorderColorOpaqueBlack); break;
		case ESamplerBorderColor::FloatOpaqueWhite:
		case ESamplerBorderColor::IntOpaqueWhite:
			Native->setBorderColor(MTL::SamplerBorderColorOpaqueWhite); break;
		default: return {};
		}
		return Native;
	}

	auto MakeMetalTypedBufferView(MTL::Buffer& Buffer, const FMetalTypedBufferPlan& Plan)
		-> NS::SharedPtr<MTL::Texture>
	{
		const FMetalAutoreleasePool Pool;
		auto* Native = MTL::TextureDescriptor::textureBufferDescriptor(Plan.Format, Plan.Width,
			Buffer.resourceOptions(), Plan.Usage);
		if (!Native) return {};
		Native->setAllowGPUOptimizedContents(false);
		return NS::TransferPtr(Buffer.newTexture(Native, Plan.Offset, Plan.RowBytes));
	}

	auto MakeMetalTextureView(MTL::Texture* Source, const FRHITextureViewDesc& Desc)
		-> NS::SharedPtr<MTL::Texture>
	{
		const FMetalAutoreleasePool Pool;
		if (!Source || Source->pixelFormat() != ToMetalPixelFormat(Desc.Format)) return {};
		// Shared view validation has already qualified access, dimensions and subresources.
		MTL::TextureType Type;
		switch (Desc.Dimension)
		{
		case ERHITextureViewDimension::Texture2D: Type = MTL::TextureType2D; break;
		case ERHITextureViewDimension::Texture2DArray: Type = MTL::TextureType2DArray; break;
		case ERHITextureViewDimension::TextureCube: Type = MTL::TextureTypeCube; break;
		case ERHITextureViewDimension::TextureCubeArray: Type = MTL::TextureTypeCubeArray; break;
		case ERHITextureViewDimension::Texture3D: Type = MTL::TextureType3D; break;
		default: return {};
		}
		// Metal view slices and resolved RHI layers both count individual cube faces.
		if (Source->sampleCount() > 1) Type = MTL::TextureType2DMultisample;
		const auto Format = Desc.Range.Aspects == ERHITextureAspect::Stencil
			? MTL::PixelFormatX32_Stencil8 : Source->pixelFormat();
		return NS::TransferPtr(Source->newTextureView(Format, Type,
			NS::Range::Make(Desc.Range.FirstMip, Desc.Range.NumMips),
			NS::Range::Make(Desc.Range.FirstArrayLayer, Desc.Range.NumArrayLayers)));
	}
}
