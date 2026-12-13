#pragma once

#include "CoreMinimal.h"

#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Asset/CookedAsset.h"

#include "Texture/TextureCubeData.h"

namespace Durin
{
	inline constexpr uint64 MaximumTextureCubePanoramaPixels = 32ull * 1024ull * 1024ull;
	inline constexpr uint32 MaximumTextureCubePanoramaDimension = 16384;
	inline constexpr uint32 MaximumProjectedTextureCubeFaceDimension = 4096;
	inline constexpr float MinimumTextureCubePanoramaExposureEV = -16.0f;
	inline constexpr float MaximumTextureCubePanoramaExposureEV = 16.0f;

	struct FTextureCubeFacesBuildSettings
	{
		bool bSRGB = true;
	};

	struct FTextureCubePanoramaBuildSettings
	{
		uint32 FaceDimension = 0;
		float ExposureEV = 0.0f;
		ETextureCubeOutput Output = ETextureCubeOutput::LDR;
	};

	// The face collection must outlive the synchronous call. Panorama views retain
	// shared, immutable storage, including when constructed from a temporary image.
	struct FTextureCubeFacesBuildInput
	{
		std::reference_wrapper<const FTextureCubeFaceImages> FaceImages;
		FTextureCubeFacesBuildSettings Settings;
	};

	struct FTextureCubePanoramaBuildInput
	{
		Image::FImageView Image;
		FTextureCubePanoramaBuildSettings Settings;
		uint8 SourceChannelCount = 4;
		bool bHasTransparency = false;
	};

	using FTextureCubePixels = std::variant<FTextureCubePanoramaBuildInput, FTextureCubeFacesBuildInput>;

	struct FTextureCubeBuildInput
	{
		FTextureCubePixels Pixels;
		ECookTargetPlatform TargetPlatform = GetHostCookPlatform();
		ECookTargetProfile TargetProfile = ECookTargetProfile::Game;
		std::function<bool()> ShouldCancel;
	};

}

#endif
