#pragma once

#include "CoreMinimal.h"

#include "TextureCompressorAPI.h"
#include "Texture/TextureCubeValidation.h"
#include "Texture/TextureCubeBuildTypes.h"

namespace Durin::TextureCubeBuilder
{
	TEXTURECOMPRESSOR_API auto ValidatePanorama(const FTextureCubePanoramaBuildInput& Input) -> std::string;
	// Builds ordinary radiance mips directly from the retained panorama, without RGBA8 scratch data.
	TEXTURECOMPRESSOR_API auto BuildHDRTextureCube(const Image::FImageView& Panorama,
		const FTextureCubePanoramaBuildSettings& Settings, std::function<bool()> ShouldCancel = {}) -> std::expected<FTextureCubePlatformData, std::string>;

	TEXTURECOMPRESSOR_API auto ProjectPanoramaToLDR(const Image::FImageView& Panorama, const FTextureCubePanoramaBuildSettings& Settings,
		const std::function<bool()>& ShouldCancel = {}) -> std::expected<FTextureCubeFaceImages, FTextureCompressorDiagnostic>;

	// Selects output resolution and the offline HDR exposure transform.
	struct FEquirectangularTextureCubeProjectionSettings
	{
		// Zero derives max(1, panorama width / 4).
		uint32 FaceDimension = 0;
		float ExposureEV = 0.0f;
	};

	// Validates the shared 2:1 and allocation contract and resolves the output face dimension.
	TEXTURECOMPRESSOR_API auto ValidateEquirectangularTextureCubeProjection(uint32 Width, uint32 Height,
		const FEquirectangularTextureCubeProjectionSettings& Settings, bool bHDR,
		uint32& OutFaceDimension) -> std::expected<void, FTextureCompressorDiagnostic>;
}
