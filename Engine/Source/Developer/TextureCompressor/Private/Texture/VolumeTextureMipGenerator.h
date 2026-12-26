#pragma once

#include "CoreMinimal.h"

#include "TextureCompressorAPI.h"
#include "Texture/VolumeTextureData.h"

namespace Durin::VolumeTextureMipGenerator
{
	// Preserve a complete supplied chain or filter a base volume along all three axes.
	TEXTURECOMPRESSOR_API auto GenerateMipChain(
		const FVolumeTextureSourceData& SourceData,
		const FVolumeTextureBuildSettings& Settings, std::span<const FSharedByteBuffer> LowerMips = {}) -> std::expected<FVolumeTexturePlatformData, std::string>;
}
