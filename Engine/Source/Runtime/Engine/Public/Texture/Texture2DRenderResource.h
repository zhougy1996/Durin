#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Texture/Texture2D.h"
#include "RenderResource.h"

namespace Durin
{
	struct FTexturePlatformData;

	// Persistent Texture2D render representation; immutable upload input is consumed by initialization.
	class FTexture2DResource final : public FTextureResource
	{
	public:
		ENGINE_API FTexture2DResource(
			FTextureReference* InTextureReference,
			std::shared_ptr<const FTexturePlatformData> InPlatformData);
		ENGINE_API explicit FTexture2DResource(FTextureReference* InTextureReference, ETextureUsage Usage);
		ENGINE_API ~FTexture2DResource() override;
		auto IsProxy() const -> bool override { return ProxyUsage.has_value(); }

		ENGINE_API auto InitRHI(FRHICommandListBase& RHICmdList) -> void override;
		auto GetFriendlyName() const -> std::string override
		{
			return "FTexture2DResource";
		}

	private:
		const std::optional<ETextureUsage> ProxyUsage;
		std::shared_ptr<const FTexturePlatformData> PlatformData;
	};
}
