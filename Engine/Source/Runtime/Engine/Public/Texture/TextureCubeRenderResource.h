#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Texture/Texture2D.h"
#include "RenderResource.h"

namespace Durin
{
	struct FTextureCubePlatformData;

	// Persistent cube render representation; immutable upload input is consumed by initialization.
	class FTextureCubeResource final : public FTextureResource
	{
	public:
		ENGINE_API FTextureCubeResource(
			FTextureReference* InTextureReference,
			std::shared_ptr<const FTextureCubePlatformData> InPlatformData);
		ENGINE_API explicit FTextureCubeResource(FTextureReference* InTextureReference);
		ENGINE_API ~FTextureCubeResource() override;
		auto IsProxy() const -> bool override { return bProxy; }

		ENGINE_API auto InitRHI(FRHICommandListBase& RHICmdList) -> void override;
		auto GetFriendlyName() const -> std::string override
		{
			return "FTextureCubeResource";
		}

	private:
		const bool bProxy = false;
		std::shared_ptr<const FTextureCubePlatformData> PlatformData;
	};
}
