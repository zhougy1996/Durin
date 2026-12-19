#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Texture/TextureDefines.h"
#include "RenderResource.h"

namespace Durin
{
	class DTexture2D;
	struct FTexturePlatformData;

	// Persistent Texture2D render representation; immutable upload input is consumed by initialization.
	class FTexture2DResource final : public FTextureResource
	{
	public:
		ENGINE_API FTexture2DResource(
			FTextureReference* InTextureReference,
			std::shared_ptr<const FTexturePlatformData> InPlatformData, const DTexture2D& Owner);
		FTexture2DResource(FTextureReference* InTextureReference,
			const FTexture2DResource* InProxiedResource);
		ENGINE_API ~FTexture2DResource() override;
		auto IsProxy() const -> bool override { return ProxiedResource != nullptr; }
		auto GetProxiedResource() const -> const FTexture2DResource* { return ProxiedResource; }
		auto GetSizeX() const -> uint32 { return IsProxy() ? ProxiedResource->GetSizeX() : Width; }
		auto GetSizeY() const -> uint32 { return IsProxy() ? ProxiedResource->GetSizeY() : Height; }

		ENGINE_API auto InitRHI(FRHICommandListBase& RHICmdList) -> void override;
		auto GetFriendlyName() const -> std::string override
		{
			return "FTexture2DResource";
		}

	private:
		friend class DTexture2D;
		static auto GetDefaultResource(ETextureUsage Usage) -> const FTexture2DResource*;

		const FTexture2DResource* const ProxiedResource = nullptr;
		const ETextureFilter Filter = ETextureFilter::Default;
		const ETextureAddress AddressX = ETextureAddress::Wrap;
		const ETextureAddress AddressY = ETextureAddress::Wrap;
		uint32 Width = 0;
		uint32 Height = 0;
		std::shared_ptr<const FTexturePlatformData> PlatformData;
	};
}
