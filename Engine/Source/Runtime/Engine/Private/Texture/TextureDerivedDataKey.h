#pragma once

#include "CoreMinimal.h"
#include "Asset/CookedAsset.h"
#include "Texture/TextureDefines.h"
#include "Texture/TextureSourceFormat.h"
#include "Texture/TextureCubeData.h"

#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA

#include "Texture/TextureDerivedData.h"
#include "Texture/ITextureCompressorModule.h"
#include "Texture/VolumeTexture.h"

namespace Durin
{
	namespace DerivedData { struct FBuildFunctionDescriptor; }
	struct FArchiveFailure;

	inline constexpr uint32 Texture2DBuildFunctionVersion = 3;
	inline constexpr uint32 TextureCubeBuildFunctionVersion = 4;
	inline constexpr uint32 VolumeTextureBuildFunctionVersion = 3;
	inline constexpr uint32 TextureBuildOutputSchemaVersion = 2;
	inline constexpr uint32 Texture2DOutputSchemaVersion = 3;

	inline constexpr std::string_view Texture2DCacheBucket = "Texture2D";
	inline constexpr std::string_view TextureCubeCacheBucket = "TextureCube";
	inline constexpr std::string_view VolumeTextureCacheBucket = "VolumeTexture";

	struct FTexture2DBuildKeyInput
	{
		FXxHash128 SourceIdentity;
		ETextureUsage Usage = ETextureUsage::Color;
		bool bSRGB = true;
		ETextureCompressionQuality CompressionQuality = ETextureCompressionQuality::Normal;
		ETextureAlphaMipMode AlphaMipMode = ETextureAlphaMipMode::Average;
		uint32 MaximumResolution = 0;
		float AlphaCoverageThreshold = 0.5f;
		uint64 BuilderVersion = 0;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		FXxHash128 RetainedDigest{};
		uint32 RetainedFormat = 0;
		// Optionally reports the first invalid field; success clears the supplied failure.
		ENGINE_API auto IsValid(FArchiveFailure* OutFailure = nullptr) const -> bool;
	};

	enum class ETextureCubeBuildSourceLayout : uint32
	{
		SixFaces = 0,
		EquirectangularPanorama = 1
	};

	struct FTextureCubeBuildKeyInput
	{
		ETextureCubeBuildSourceLayout SourceLayout = ETextureCubeBuildSourceLayout::SixFaces;
		ETextureSourceFormat SourceFormat = ETextureSourceFormat::RGBA8;
		ETextureCubeOutput Output = ETextureCubeOutput::LDR;
		// Identity of the complete ordered canonical source, including every face.
		FXxHash128 CanonicalSourceIdentity;
		uint32 FaceDimension = 0;
		float ExposureEV = 0.0f;
		bool bSRGB = true;
		uint64 BuilderVersion = 0;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		// Optionally reports the first invalid field; success clears the supplied failure.
		ENGINE_API auto IsValid(FArchiveFailure* OutFailure = nullptr) const -> bool;
	};

	struct FVolumeTextureBuildKeyInput
	{
		FXxHash128 CanonicalSourceIdentity;
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 Depth = 0;
		FVolumeTextureBuildSettings Settings;
		uint64 BuilderVersion = 0;
		uint32 SourcePayloadSchemaVersion = VolumeTextureSourcePayloadSchemaVersion;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		// Optionally reports the first invalid field; success clears the supplied failure.
		ENGINE_API auto IsValid(FArchiveFailure* OutFailure = nullptr) const -> bool;
	};

#if DURIN_WITH_EDITOR
	ENGINE_API auto GetTextureBuildDescriptor(ETextureBuildKind TextureKind)
		-> DerivedData::FBuildFunctionDescriptor;
#endif
}

#endif
