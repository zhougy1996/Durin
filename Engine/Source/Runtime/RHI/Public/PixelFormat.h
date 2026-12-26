#pragma once

#include "CoreMinimal.h"
#include "Image/ImageLayout.h"

#include "RHIAPI.h"
#include "HAL/GenericPlatform.h"

namespace Durin
{
	// Enumerates the storage formats supported by the backend-neutral RHI contract.
	enum class EPixelFormat : uint8
	{
		Unknown,

		R8_UINT,
		R8_SINT,
		R8_UNORM,
		R8_SNORM,
		RG8_UINT,
		RG8_SINT,
		RG8_UNORM,
		RG8_SNORM,
		R16_UINT,
		R16_SINT,
		R16_UNORM,
		R16_SNORM,
		R16_FLOAT,
		BGRA4_UNORM,
		B5G6R5_UNORM,
		B5G5R5A1_UNORM,
		RGBA8_UINT,
		RGBA8_SINT,
		RGBA8_UNORM,
		RGBA8_SNORM,
		BGRA8_UNORM,
		BGRX8_UNORM,
		SRGBA8_UNORM,
		SBGRA8_UNORM,
		SBGRX8_UNORM,
		R10G10B10A2_UNORM,
		R11G11B10_FLOAT,
		RG16_UINT,
		RG16_SINT,
		RG16_UNORM,
		RG16_SNORM,
		RG16_FLOAT,
		R32_UINT,
		R32_SINT,
		R32_FLOAT,
		RGBA16_UINT,
		RGBA16_SINT,
		RGBA16_FLOAT,
		RGBA16_UNORM,
		RGBA16_SNORM,
		RG32_UINT,
		RG32_SINT,
		RG32_FLOAT,
		RGB32_UINT,
		RGB32_SINT,
		RGB32_FLOAT,
		RGBA32_UINT,
		RGBA32_SINT,
		RGBA32_FLOAT,

		D16,
		D24S8,
		X24G8_UINT,
		D32,
		D32S8,
		X32G8_UINT,

		BC1_UNORM,
		BC1_UNORM_SRGB,
		BC2_UNORM,
		BC2_UNORM_SRGB,
		BC3_UNORM,
		BC3_UNORM_SRGB,
		BC4_UNORM,
		BC4_SNORM,
		BC5_UNORM,
		BC5_SNORM,
		BC6H_UFLOAT,
		BC6H_SFLOAT,
		BC7_UNORM,
		BC7_UNORM_SRGB,

		Count,
	};
	static_assert(static_cast<uint8>(EPixelFormat::Count) <= 255, "EPixelFormat must fit in uint8");

	// Classifies how texel channel bits are interpreted by shaders and hardware.
	enum class EPixelFormatKind : uint8
	{
		Integer,
		Normalized,
		Float,
		DepthStencil
	};

	// Describes block layout and channel semantics for one pixel format.
	struct FPixelFormatInfo
	{
		EPixelFormat Format;
		const char* Name;
		uint8_t BytesPerBlock;
		uint8_t BlockSize;
		EPixelFormatKind Kind;
		bool bHasRed : 1;
		bool bHasGreen : 1;
		bool bHasBlue : 1;
		bool bHasAlpha : 1;
		bool bHasDepth : 1;
		bool bHasStencil : 1;
		bool bIsSigned : 1;
		bool bIsSRGB : 1;
	};

	// Describes the tightly packed block layout for a two-dimensional texture region.
	struct FPixelFormatLayout
	{
		uint64 BlocksWide = 0;
		uint64 BlocksHigh = 0;
		uint64 RowPitch = 0;
		uint64 DataSize = 0;
	};

	RHI_API auto GetPixelFormatInfo(EPixelFormat Format) -> const FPixelFormatInfo&;
	RHI_API auto GetPixelFormatMipLayout(EPixelFormat Format, Image::FImageExtent Extent) -> Image::FTightImageLayout;
	RHI_API auto GetPixelFormatLayout(EPixelFormat Format, uint32 Width, uint32 Height) -> FPixelFormatLayout;

} // namespace Durin
