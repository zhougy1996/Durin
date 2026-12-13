#pragma once

#include "CoreMinimal.h"

#include "TextureCompressorAPI.h"
#include "Texture/TextureCubeBuildTypes.h"

namespace Durin
{
	// Returns no partial product on failure or cancellation.
	TEXTURECOMPRESSOR_API auto BuildTextureCube(
		const FTextureCubeBuildInput& Request) -> std::expected<FTextureCubePlatformData, std::string>;
}
