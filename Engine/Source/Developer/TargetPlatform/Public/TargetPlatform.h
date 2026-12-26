#pragma once

#include "CoreMinimal.h"
#include "Misc/TargetIdentity.h"
#include "Image/Image.h"
#include "RHIDefinitions.h"
#include "PixelFormat.h"
#include "TargetPlatformAPI.h"

namespace Durin
{
	enum class ETargetTextureUsage : uint8 { Color, Normal, DataMask };

	struct FTargetTextureFormatRequest
	{
		ETargetTextureUsage Usage;
		Image::ERawImageFormat SourceFormat = Image::ERawImageFormat::RGBA8;
		bool bSRGB = false;
		bool bHasTransparency = false;
	};

	class ITargetPlatform
	{
	public:
		virtual ~ITargetPlatform() = default;
		virtual auto GetPlatform() const -> ECookTargetPlatform = 0;
		virtual auto GetShaderTarget() const -> const FShaderTargetIdentity& = 0;
		virtual auto GetCookedShaderTarget() const -> FShaderTargetIdentity = 0;
		virtual auto GetTextureFormat(const FTargetTextureFormatRequest& Request) const -> EPixelFormat = 0;
		virtual auto SupportsCollisionPayload() const -> bool = 0;
	};

	TARGETPLATFORM_API auto ResolveTargetPlatform(ECookTargetPlatform Platform) -> const ITargetPlatform*;
}
