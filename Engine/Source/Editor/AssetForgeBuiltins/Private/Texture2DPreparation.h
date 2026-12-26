#pragma once

#include "CoreMinimal.h"

namespace Durin::AssetForge::Builtins
{
	enum class ETexture2DDecoder : uint8 { Raster, DDS };

	struct FTexture2DFileFormat
	{
		std::string_view Extension;
		ETexture2DDecoder Decoder;
	};

	inline constexpr FTexture2DFileFormat Texture2DFileFormats[] = {
		{"png", ETexture2DDecoder::Raster},
		{"jpg", ETexture2DDecoder::Raster},
		{"jpeg", ETexture2DDecoder::Raster},
		{"bmp", ETexture2DDecoder::Raster},
		{"tga", ETexture2DDecoder::Raster},
		{"dds", ETexture2DDecoder::DDS}
	};
}
