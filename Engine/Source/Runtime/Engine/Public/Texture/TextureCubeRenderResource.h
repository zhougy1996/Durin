#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Texture/TextureDefines.h"
#include "RenderResource.h"

namespace Durin
{
	class DTextureCube;
	struct FTextureCubePlatformData;

	// Persistent cube render representation; immutable upload input is consumed by initialization.
	class FTextureCubeResource final : public FTextureResource
	{
	public:
		ENGINE_API FTextureCubeResource(
			FTextureReference* InTextureReference,
			std::shared_ptr<const FTextureCubePlatformData> InPlatformData, const DTextureCube& Owner);
		FTextureCubeResource(FTextureReference* InTextureReference,
			const FTextureCubeResource* InProxiedResource);
		ENGINE_API ~FTextureCubeResource() override;
		auto IsProxy() const -> bool override { return ProxiedResource != nullptr; }
		auto GetProxiedResource() const -> const FTextureCubeResource* { return ProxiedResource; }
		auto GetSizeX() const -> uint32 { return IsProxy() ? ProxiedResource->GetSizeX() : Width; }
		auto GetSizeY() const -> uint32 { return IsProxy() ? ProxiedResource->GetSizeY() : Height; }

		ENGINE_API auto InitRHI(FRHICommandListBase& RHICmdList) -> void override;
		auto GetFriendlyName() const -> std::string override
		{
			return "FTextureCubeResource";
		}

	private:
		friend class DTextureCube;
		static auto GetDefaultResource() -> const FTextureCubeResource*;

		const FTextureCubeResource* const ProxiedResource = nullptr;
		const ETextureFilter Filter = ETextureFilter::Default;
		uint32 Width = 0;
		uint32 Height = 0;
		std::shared_ptr<const FTextureCubePlatformData> PlatformData;
	};
}
