#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "TextureDefines.gen.h"

namespace Durin
{
	DENUM()
	enum class ETextureFilter : uint8
	{
		Default,
		Nearest,
		Bilinear,
		Trilinear,
		NearestNoMip,
		LinearNoMip,
		NearestMipmapLinear
	};

	DENUM()
	enum class ETextureAddress : uint8
	{
		Wrap,
		Clamp,
		Mirror
	};

	// Selects semantic color handling and platform-build defaults for a texture.
	DENUM()
	enum class ETextureUsage : uint8
	{
		Color,
		Normal,
		DataMask DMETA(DisplayName = "Data / Mask")
	};

	// Controls the offline desktop block-compression search effort.
	DENUM(DisplayName = "Texture Compression Quality")
	enum class ETextureCompressionQuality : uint8
	{
		Low,
		Normal,
		High
	};

	// Controls how Color texture alpha is filtered into smaller mip levels.
	DENUM(DisplayName = "Texture Alpha Mip Mode")
	enum class ETextureAlphaMipMode : uint8
	{
		Average,
		PreserveCoverage DMETA(DisplayName = "Preserve Coverage")
	};

	ENGINE_API auto IsValidTextureUsage(ETextureUsage Usage) -> bool;
	ENGINE_API auto GetDefaultTextureSRGB(ETextureUsage Usage) -> bool;
	ENGINE_API auto IsValidTextureCompressionQuality(
		ETextureCompressionQuality Quality) -> bool;
	ENGINE_API auto IsValidTextureAlphaMipMode(ETextureAlphaMipMode Mode) -> bool;
	ENGINE_API auto IsValidTextureAlphaCoverageThreshold(float Threshold) -> bool;
}
