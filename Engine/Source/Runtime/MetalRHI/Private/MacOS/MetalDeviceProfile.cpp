#include "MetalDeviceProfile.h"
#include "Backend/RHIValidation.h"
#include "Backend/RHITextureLimits.h"
#include "MetalShaderFormat.h"

namespace Durin
{
	namespace
	{
		using DimensionMask = ERHITextureDimensionFlags;
		using Usage = ETextureCreateFlags;

		// Apple family 9 baseline. Array layers in RHI always count faces.
		constexpr uint32 Max2D = 16384;
		constexpr uint32 MaxVolume = 2048;
		constexpr uint32 MaxLayers = 2048;
		// Conservative initial texel-view budget, independent of texture edge limits.
		constexpr uint32 MaxTypedElements = 16384;
		constexpr auto Copy = Usage::SourceCopy | Usage::DestinationCopy | Usage::CPUReadback;
		constexpr auto Sampled = Copy | Usage::ShaderResource;
		constexpr auto Color = Sampled | Usage::RenderTargetable;
		constexpr auto Compressed = Usage::ShaderResource | Usage::CPUReadback;
		constexpr auto Flat = DimensionMask::Texture2D;
		constexpr auto Cube = Flat | DimensionMask::TextureCube;
		constexpr auto Array = Flat | DimensionMask::Texture2DArray;
		constexpr auto Volume = Flat | DimensionMask::Texture3D;
		constexpr auto Shapes = Cube | Array | Volume | DimensionMask::TextureCubeArray;

		struct FTextureShape
		{
			MTL::TextureType Type;
			Usage Usages;
		};

		auto GetShape(DimensionMask Dimension) -> FTextureShape
		{
			switch (Dimension)
			{
			case DimensionMask::Texture2D: return {MTL::TextureType2D, Color | Usage::Storage | Usage::DepthStencilTargetable};
			case DimensionMask::Texture2DArray: return {MTL::TextureType2DArray, Sampled | Usage::Storage | Usage::DepthStencilTargetable};
			case DimensionMask::Texture3D: return {MTL::TextureType3D, Sampled | Usage::Storage};
			case DimensionMask::TextureCube: return {MTL::TextureTypeCube, Color | Usage::Storage};
			case DimensionMask::TextureCubeArray: return {MTL::TextureTypeCubeArray, Sampled | Usage::Storage};
			default: return {};
			}
		}
	}

	auto SupportsMetalMultisampling(EPixelFormat Format) -> bool
	{
		return Format == EPixelFormat::RGBA8_UNORM || Format == EPixelFormat::RGBA16_FLOAT
			|| Format == EPixelFormat::D32 || Format == EPixelFormat::D32S8;
	}

	auto GetMetalFormatInfo(EPixelFormat Format) -> FMetalFormatInfo
	{
		switch (Format)
		{
		case EPixelFormat::R8_UNORM: return {MTL::PixelFormatR8Unorm, Volume, Color, true, Flat};
		case EPixelFormat::RG8_UNORM: return {MTL::PixelFormatRG8Unorm, Flat, Sampled};
		case EPixelFormat::R16_UNORM: return {MTL::PixelFormatR16Unorm, Flat, Sampled};
		case EPixelFormat::R16_FLOAT: return {MTL::PixelFormatR16Float, Flat, Sampled};
		case EPixelFormat::R32_FLOAT: return {MTL::PixelFormatR32Float, Flat, Color, true};
		case EPixelFormat::RGBA8_UNORM: return {MTL::PixelFormatRGBA8Unorm, Shapes, Color, true, Shapes};
		case EPixelFormat::BGRA8_UNORM: return {MTL::PixelFormatBGRA8Unorm, Flat, Color, true};
		case EPixelFormat::SRGBA8_UNORM: return {MTL::PixelFormatRGBA8Unorm_sRGB, Flat, Color, true};
		case EPixelFormat::SBGRA8_UNORM: return {MTL::PixelFormatBGRA8Unorm_sRGB, Flat, Color, true};
		case EPixelFormat::R11G11B10_FLOAT: return {MTL::PixelFormatRG11B10Float, Flat, Color, true};
		case EPixelFormat::RGBA16_FLOAT: return {MTL::PixelFormatRGBA16Float, Shapes, Color, true, Shapes};
		case EPixelFormat::RGBA32_FLOAT: return {MTL::PixelFormatRGBA32Float, Cube, Sampled};
		case EPixelFormat::RG32_UINT: return {MTL::PixelFormatRG32Uint, Flat, Color};
		case EPixelFormat::D32S8: return {MTL::PixelFormatDepth32Float_Stencil8, Array, Usage::ShaderResource | Usage::DepthStencilTargetable};
		case EPixelFormat::D32: return {MTL::PixelFormatDepth32Float, Array, Sampled | Usage::DepthStencilTargetable};
		case EPixelFormat::BC1_UNORM: return {MTL::PixelFormatBC1_RGBA, Cube, Compressed};
		case EPixelFormat::BC1_UNORM_SRGB: return {MTL::PixelFormatBC1_RGBA_sRGB, Cube, Compressed};
		case EPixelFormat::BC3_UNORM: return {MTL::PixelFormatBC3_RGBA, Cube, Compressed};
		case EPixelFormat::BC3_UNORM_SRGB: return {MTL::PixelFormatBC3_RGBA_sRGB, Cube, Compressed};
		case EPixelFormat::BC5_UNORM: return {MTL::PixelFormatBC5_RGUnorm, Cube, Compressed};
		case EPixelFormat::BC5_SNORM: return {MTL::PixelFormatBC5_RGSnorm, Cube, Compressed};
		case EPixelFormat::BC7_UNORM: return {MTL::PixelFormatBC7_RGBAUnorm, Cube, Compressed};
		case EPixelFormat::BC7_UNORM_SRGB: return {MTL::PixelFormatBC7_RGBAUnorm_sRGB, Cube, Compressed};
		default: return {};
		}
	}

	// Typed formats have their own eligibility. Integer texels do not imply attachment support.
	static auto TypedFormat(EPixelFormat Format) -> MTL::PixelFormat
	{
		if (Format == EPixelFormat::R32_UINT) return MTL::PixelFormatR32Uint;
		if (Format == EPixelFormat::R32_SINT) return MTL::PixelFormatR32Sint;
		return ToMetalPixelFormat(Format);
	}

	auto FMetalDeviceProfile::ResolveTypedBuffer(const FRHIViewDesc::FViewInfo& Info, uint64 BufferSize) const
		-> std::expected<FMetalTypedBufferPlan, std::string_view>
	{
		const auto& Range = Info.Buffer;
		if (!Info.IsBuffer() || Range.Type != ERHIBufferViewType::Formatted || Range.Format >= EPixelFormat::Count)
			return std::unexpected("expected a typed buffer view");
		const auto Alignment = TypedBufferAlignments[size_t(Range.Format)];
		if (!Alignment) return std::unexpected("typed buffer format unavailable");
		if (Range.Offset % Alignment) return std::unexpected("misaligned typed buffer offset");
		// Only expose complete texels in the resolved range. Never round into an adjacent view.
		if (!Info.Stride || Info.Stride != GetPixelFormatInfo(Range.Format).BytesPerBlock || !Range.Size
			|| Range.Size % Info.Stride || Range.Size / Info.Stride > MaxTypedElements)
			return std::unexpected("invalid typed buffer stride or range");
		const uint64 RowBytes = ((Range.Size + Alignment - 1) / Alignment) * Alignment;
		if (Range.Offset > BufferSize || RowBytes > BufferSize - Range.Offset)
			return std::unexpected("aligned typed buffer row exceeds backing allocation");
		const auto Usage = Info.IsSRV() ? MTL::TextureUsageShaderRead : MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite;
		return FMetalTypedBufferPlan{TypedFormat(Range.Format), Usage, Range.Offset, Range.Size / Info.Stride, RowBytes};
	}

	auto FMetalDeviceProfile::Probe(MTL::Device& Device) -> FMetalDeviceProfile
	{
		FMetalDeviceProfile Profile{.bBC = Device.supportsBCTextureCompression(), .bFloat32Filtering = Device.supports32BitFloatFiltering()};
		if (Device.supportsTextureSampleCount(2)) Profile.Samples |= ERHISampleCountFlags::Samples2;
		if (Device.supportsTextureSampleCount(4)) Profile.Samples |= ERHISampleCountFlags::Samples4;
		for (auto Format : {EPixelFormat::R32_UINT, EPixelFormat::R32_SINT, EPixelFormat::R32_FLOAT,
			EPixelFormat::RGBA8_UNORM, EPixelFormat::RGBA16_FLOAT, EPixelFormat::RGBA32_FLOAT})
			Profile.TypedBufferAlignments[size_t(Format)] = Device.minimumTextureBufferAlignmentForPixelFormat(TypedFormat(Format));
		return Profile;
	}

	static constexpr auto BaseCapabilities() -> FRHICapabilities
	{
		FRHICapabilities Caps;
		Caps.SupportedTextureDimensions = Shapes;
		Caps.MaxTextureDimension2D = Max2D;
		Caps.MaxTextureDimensionCube = Max2D;
		Caps.MaxTextureDimension3D = MaxVolume;
		Caps.MaxTextureArrayLayers = MaxLayers;
		Caps.MaxColorAttachments = MaxSimultaneousRenderTargets;
		// Conservative limits for the existing binding layout and single-queue encoders.
		Caps.MinStorageBufferOffsetAlignment = 16;
		Caps.MaxStorageBufferRange = 1u << 27;
		Caps.MaxFragmentSampledImages = 16;
		Caps.MaxFragmentSamplers = ShaderFormat::MaximumMetalSamplers;
		Caps.MaxFragmentUniformBuffers = 16;
		// Material compilation uses a conservative combined-resource budget.
		Caps.MaxFragmentResources = 31;
		Caps.MaxUniformBufferRange = 65536;
		Caps.MinUniformBufferOffsetAlignment = 16;
		Caps.MaxComputeWorkGroupCount = {65535, 65535, 65535};
		Caps.bSupportsIndirectDraw = true;
		Caps.bSupportsIndirectDispatch = true;
		return Caps;
	}

	auto FMetalDeviceProfile::SupportsLinearFiltering(EPixelFormat Format) const -> bool
	{
		const auto Info = GetMetalFormatInfo(Format);
		if (!Info.Supports(Usage::ShaderResource)) return false;
		if (GetPixelFormatInfo(Format).BlockSize > 1) return bBC;
		if (Format == EPixelFormat::R32_FLOAT || Format == EPixelFormat::RGBA32_FLOAT)
			return bFloat32Filtering;
		return GetPixelFormatInfo(Format).Kind != EPixelFormatKind::Integer;
	}

	auto FMetalDeviceProfile::Capabilities() const -> FRHICapabilities
	{
		auto Caps = BaseCapabilities();
		Caps.ColorSampleCounts = Caps.DepthSampleCounts = Samples;
		Caps.bSupportsNonSolidFill = true;
		Caps.bSupportsDepthClamp = true;
		Caps.bSupportsSkyLighting = SupportsLinearFiltering(EPixelFormat::RGBA32_FLOAT)
			&& SupportsLinearFiltering(EPixelFormat::RGBA16_FLOAT)
			&& EnumHasAllFlags(GetMetalFormatInfo(EPixelFormat::RGBA16_FLOAT).StorageDimensions, Cube);
		return Caps;
	}

	auto FMetalDeviceProfile::ResolveTexture(const FRHITextureCreateDesc& Desc) const
		-> std::expected<FMetalTexturePlan, std::string_view>
	{
		if (const auto Valid = ValidateTextureCreateDesc(Desc); !Valid)
			return std::unexpected(ToString(Valid.error()));

		const auto Format = GetMetalFormatInfo(Desc.Format);
		if (Format.Native == MTL::PixelFormatInvalid) return std::unexpected("unmapped pixel format");
		if (!bBC && GetPixelFormatInfo(Desc.Format).BlockSize > 1) return std::unexpected("BC compression unavailable");
		const auto Dimension = ResolveTextureDimension(Desc, BaseCapabilities());
		if (!Dimension) return std::unexpected(Dimension.error());
		if (!EnumHasAnyFlags(Format.Dimensions, *Dimension)) return std::unexpected("format does not support dimension");
		const auto Shape = GetShape(*Dimension);
		const bool Multisampled = Desc.NumSamples > 1;
		if (Multisampled && (*Dimension != Flat || !SupportsMetalMultisampling(Desc.Format)
			|| !EnumHasAnyFlags(Samples, static_cast<ERHISampleCountFlags>(Desc.NumSamples))
			|| !EnumHasAnyFlags(Desc.Flags, Usage::RenderTargetable | Usage::DepthStencilTargetable)
			|| EnumHasAnyFlags(Desc.Flags, Copy)))
			return std::unexpected("unsupported multisample attachment");
		const bool Resolve = EnumHasAnyFlags(Desc.Flags, Usage::ResolveTargetable);
		if (Resolve && (!EnumHasAnyFlags(*Dimension, Array) || !SupportsMetalMultisampling(Desc.Format)
			|| !Format.Supports(Usage::RenderTargetable)))
			return std::unexpected("unsupported color resolve destination");
		const auto Usages = Desc.Flags & ~Usage::ResolveTargetable;
		if (Desc.Flags == Usage::None) return std::unexpected("missing texture usage");
		if (!Format.Supports(Usages, *Dimension)) return std::unexpected("unsupported format usage for dimension");
		if (!EnumHasAllFlags(Shape.Usages, Usages)) return std::unexpected("unsupported dimension usage");

		MTL::TextureUsage NativeUsage = MTL::TextureUsageUnknown;
		if (Resolve || EnumHasAnyFlags(Desc.Flags, Usage::RenderTargetable | Usage::DepthStencilTargetable))
		{
			if (!Resolve && Desc.NumMips != 1) return std::unexpected("attachments require one mip");
			NativeUsage |= MTL::TextureUsageRenderTarget;
		}
		if (EnumHasAnyFlags(Desc.Flags, Usage::ShaderResource)) NativeUsage |= MTL::TextureUsageShaderRead;
		if (EnumHasAnyFlags(Desc.Flags, Usage::Storage)) NativeUsage |= MTL::TextureUsageShaderWrite;
		if (Desc.Format == EPixelFormat::D32S8 && EnumHasAnyFlags(Desc.Flags, Usage::ShaderResource))
			NativeUsage |= MTL::TextureUsagePixelFormatView;
		const uint32 Layers = EnumHasAnyFlags(*Dimension, DimensionMask::TextureCube | DimensionMask::TextureCubeArray)
			? Desc.ArraySize / TextureCubeFaceCount : Desc.ArraySize;
		return FMetalTexturePlan{Format.Native, Multisampled ? MTL::TextureType2DMultisample : Shape.Type, NativeUsage, Layers,
			uint32(Desc.Extent.x), uint32(Desc.Extent.y), Desc.Depth, Desc.NumMips, Desc.NumSamples};
	}
}
