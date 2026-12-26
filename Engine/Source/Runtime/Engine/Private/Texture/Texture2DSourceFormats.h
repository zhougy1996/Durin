#pragma once

#include "CoreMinimal.h"
#include "Image/Image.h"
#include "Texture/TextureSource.h"

namespace Durin::TexturePrivate
{
	// The DDC input representation describes the resolved bytes, independently
	// of how those bytes were encoded or stored in the authored package.
	struct FTexture2DSourceFormat
	{
		ETextureSourceFormat Source;
		Image::ERawImageFormat Raw;
		std::string_view Representation;
	};

	inline constexpr FTexture2DSourceFormat Texture2DSourceFormats[] = {
		{ETextureSourceFormat::RGBA8, Image::ERawImageFormat::RGBA8, "Texture2D.RGBA8"},
		{ETextureSourceFormat::R8_UNORM, Image::ERawImageFormat::G8, "Texture2D.G8"},
		{ETextureSourceFormat::G16_UNORM, Image::ERawImageFormat::G16, "Texture2D.G16"},
		{ETextureSourceFormat::RG8_UNORM, Image::ERawImageFormat::RG8, "Texture2D.RG8"},
		{ETextureSourceFormat::R16_FLOAT, Image::ERawImageFormat::R16F, "Texture2D.R16F"},
		{ETextureSourceFormat::RGBA16_FLOAT, Image::ERawImageFormat::RGBA16F, "Texture2D.RGBA16F"}
	};

	inline auto GetInputFormat(const FTextureSource& Source) -> ETextureSourceFormat
	{
		// Untagged grayscale imports retain their historical expanded representation.
		const auto Format = Source.GetFormat();
		if ((Format == ETextureSourceFormat::R8_UNORM || Format == ETextureSourceFormat::G16_UNORM)
			&& Source.GetGammaSpace() != ETextureSourceGammaSpace::Linear)
			return ETextureSourceFormat::RGBA8;
		return Format;
	}
}
