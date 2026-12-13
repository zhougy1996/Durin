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

	struct FTextureCubePanoramaImage
	{
		FByteBuffer Pixels;
		uint32 Width = 0;
		uint32 Height = 0;
		uint8 SourceChannelCount = 0;
		bool bHasTransparency = false;
	};

	struct FTextureCubePanoramaFloatImage
	{
		std::vector<float> Pixels;
		uint32 Width = 0;
		uint32 Height = 0;
	};

	struct FTextureCubeFacesBuildInput
	{
		FTextureCubeFaceImages FaceImages;
		FTextureCubeFacesBuildSettings Settings;
	};

	struct FTextureCubePanoramaBuildInput
	{
		std::variant<FTextureCubePanoramaImage, FTextureCubePanoramaFloatImage> Image;
		FTextureCubePanoramaBuildSettings Settings;
	};

	// Recipe alternatives borrow immutable pixels for one synchronous invocation.
	struct FTextureCubeLDRBuildInput
	{
		std::reference_wrapper<const FTextureCubeFaceImages> FaceImages;
		bool bSRGB = true;
	};

	struct FTextureCubePanoramaRecipe
	{
		std::reference_wrapper<const Image::FImage> Panorama;
		FTextureCubePanoramaBuildSettings Settings;
	};

	struct FTextureCubeBuildInput
	{
		std::variant<FTextureCubeLDRBuildInput, FTextureCubePanoramaRecipe> Pixels;
		ECookTargetPlatform TargetPlatform = GetHostCookPlatform();
		ECookTargetProfile TargetProfile = ECookTargetProfile::Game;
		std::function<bool()> ShouldCancel;
	};

}

#endif
