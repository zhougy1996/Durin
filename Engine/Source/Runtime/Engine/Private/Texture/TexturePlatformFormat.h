#pragma once

#include "CoreMinimal.h"

#include "Texture/TextureDerivedData.h"

namespace Durin::TexturePrivate
{
	inline auto ToStablePixelFormat(EPixelFormat Format, ETextureStablePixelFormat& OutFormat) -> bool
	{
		switch (Format)
		{
		case EPixelFormat::RGBA32_FLOAT: OutFormat = ETextureStablePixelFormat::RGBA32_FLOAT; return true;
		case EPixelFormat::BC1_UNORM: OutFormat = ETextureStablePixelFormat::BC1_UNORM; return true;
		case EPixelFormat::BC1_UNORM_SRGB: OutFormat = ETextureStablePixelFormat::BC1_UNORM_SRGB; return true;
		case EPixelFormat::BC3_UNORM: OutFormat = ETextureStablePixelFormat::BC3_UNORM; return true;
		case EPixelFormat::BC3_UNORM_SRGB: OutFormat = ETextureStablePixelFormat::BC3_UNORM_SRGB; return true;
		case EPixelFormat::BC5_UNORM: OutFormat = ETextureStablePixelFormat::BC5_UNORM; return true;
		case EPixelFormat::BC7_UNORM: OutFormat = ETextureStablePixelFormat::BC7_UNORM; return true;
		case EPixelFormat::BC7_UNORM_SRGB: OutFormat = ETextureStablePixelFormat::BC7_UNORM_SRGB; return true;
		default: return false;
		}
	}

	inline auto FromStablePixelFormat(uint32 StableFormat, EPixelFormat& OutFormat) -> bool
	{
		switch (static_cast<ETextureStablePixelFormat>(StableFormat))
		{
		case ETextureStablePixelFormat::RGBA32_FLOAT: OutFormat = EPixelFormat::RGBA32_FLOAT; return true;
		case ETextureStablePixelFormat::BC1_UNORM: OutFormat = EPixelFormat::BC1_UNORM; return true;
		case ETextureStablePixelFormat::BC1_UNORM_SRGB: OutFormat = EPixelFormat::BC1_UNORM_SRGB; return true;
		case ETextureStablePixelFormat::BC3_UNORM: OutFormat = EPixelFormat::BC3_UNORM; return true;
		case ETextureStablePixelFormat::BC3_UNORM_SRGB: OutFormat = EPixelFormat::BC3_UNORM_SRGB; return true;
		case ETextureStablePixelFormat::BC5_UNORM: OutFormat = EPixelFormat::BC5_UNORM; return true;
		case ETextureStablePixelFormat::BC7_UNORM: OutFormat = EPixelFormat::BC7_UNORM; return true;
		case ETextureStablePixelFormat::BC7_UNORM_SRGB: OutFormat = EPixelFormat::BC7_UNORM_SRGB; return true;
		default: return false;
		}
	}

	// The linear formats overlap, but the two families have distinct allowlists.
	struct FLinearPlatformFormat
	{
		EPixelFormat Pixel;
		ETextureStablePixelFormat Stable;
		bool Texture2D;
		bool Volume;
	};

	inline constexpr FLinearPlatformFormat LinearFormats[] = {
		{EPixelFormat::R8_UNORM, ETextureStablePixelFormat::R8_UNORM, true, true},
		{EPixelFormat::R16_UNORM, ETextureStablePixelFormat::R16_UNORM, true, false},
		{EPixelFormat::RG8_UNORM, ETextureStablePixelFormat::RG8_UNORM, true, true},
		{EPixelFormat::RGBA8_UNORM, ETextureStablePixelFormat::RGBA8_UNORM, false, true},
		{EPixelFormat::R16_FLOAT, ETextureStablePixelFormat::R16_FLOAT, true, true},
		{EPixelFormat::RGBA16_FLOAT, ETextureStablePixelFormat::RGBA16_FLOAT, true, true}
	};

	inline auto ToTexture2DStableFormat(EPixelFormat Format, ETextureStablePixelFormat& OutFormat) -> bool
	{
		for (const auto& Entry : LinearFormats)
			if (Entry.Texture2D && Entry.Pixel == Format) { OutFormat = Entry.Stable; return true; }
		return ToStablePixelFormat(Format, OutFormat);
	}

	inline auto FromTexture2DStableFormat(uint32 StableFormat, EPixelFormat& OutFormat) -> bool
	{
		for (const auto& Entry : LinearFormats)
			if (Entry.Texture2D && uint32(Entry.Stable) == StableFormat) { OutFormat = Entry.Pixel; return true; }
		return FromStablePixelFormat(StableFormat, OutFormat);
	}

	inline auto ToVolumeStableFormat(EPixelFormat Format, ETextureStablePixelFormat& OutFormat) -> bool
	{
		for (const auto& Entry : LinearFormats)
			if (Entry.Volume && Entry.Pixel == Format) { OutFormat = Entry.Stable; return true; }
		return false;
	}

	inline auto FromVolumeStableFormat(uint32 StableFormat, EPixelFormat& OutFormat) -> bool
	{
		for (const auto& Entry : LinearFormats)
			if (Entry.Volume && uint32(Entry.Stable) == StableFormat) { OutFormat = Entry.Pixel; return true; }
		return false;
	}
}
