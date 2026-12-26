#pragma once

#include "CoreMinimal.h"
#include "RHICapabilities.h"
#include "RHIResources.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	struct FMetalFormatInfo
	{
		MTL::PixelFormat Native = MTL::PixelFormatInvalid;
		ERHITextureDimensionFlags Dimensions = ERHITextureDimensionFlags::None;
		// Storage is qualified separately for each dimension.
		ETextureCreateFlags Usages = ETextureCreateFlags::None;
		bool bBlendable = false;
		ERHITextureDimensionFlags StorageDimensions = ERHITextureDimensionFlags::None;

		auto Supports(ETextureCreateFlags Usage, ERHITextureDimensionFlags Shape = ERHITextureDimensionFlags::None) const -> bool
		{
			auto Allowed = Usages;
			if (EnumHasAnyFlags(StorageDimensions, Shape)) Allowed |= ETextureCreateFlags::Storage;
			return EnumHasAllFlags(Allowed, Usage);
		}
	};

	auto SupportsMetalMultisampling(EPixelFormat Format) -> bool;
	auto GetMetalFormatInfo(EPixelFormat Format) -> FMetalFormatInfo;
	inline auto ToMetalPixelFormat(EPixelFormat Format) -> MTL::PixelFormat
	{
		return GetMetalFormatInfo(Format).Native;
	}

	// Plain values only. Support queries never construct a native descriptor or texture.
	struct FMetalTexturePlan
	{
		MTL::PixelFormat Format;
		MTL::TextureType Type;
		MTL::TextureUsage Usage;
		uint32 ArrayLength;
		uint32 Width;
		uint32 Height;
		uint32 Depth;
		uint32 Mips;
		uint32 Samples;
	};

	struct FMetalTypedBufferPlan
	{
		MTL::PixelFormat Format;
		MTL::TextureUsage Usage;
		uint64 Offset;
		uint64 Width;
		uint64 RowBytes;
	};

	// The macOS backend requires Apple family 9. Keep optional device facts separate
	// from the formats and operations implemented by the command encoders.
	struct FMetalDeviceProfile
	{
		static constexpr uint32 MaxVertexAttributes = 31;
		ERHISampleCountFlags Samples = ERHISampleCountFlags::Samples1;
		bool bBC = false;
		bool bFloat32Filtering = false;
		std::array<uint32, size_t(EPixelFormat::Count)> TypedBufferAlignments{};

		auto ResolveTypedBuffer(const FRHIViewDesc::FViewInfo& Info, uint64 BufferSize) const
			-> std::expected<FMetalTypedBufferPlan, std::string_view>;

		static auto Probe(MTL::Device& Device) -> FMetalDeviceProfile;
		auto SupportsLinearFiltering(EPixelFormat Format) const -> bool;
		auto Capabilities() const -> FRHICapabilities;
		auto ResolveTexture(const FRHITextureCreateDesc& Desc) const
			-> std::expected<FMetalTexturePlan, std::string_view>;
	};
}
