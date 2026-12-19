#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RHIResources.h"

	namespace Durin
{
	class FRHITexture;

	// Identifies renderer-owned fallback textures that are always safe to bind.
	enum class EDefaultTexture : uint8
	{
		White,
		Black,
		FlatNormal
	};

	RENDERER_API auto GetDefaultTexture_RenderThread(EDefaultTexture Texture) -> FRHITexture*;
	RENDERER_API auto GetDefaultCubeTexture_RenderThread() -> FRHITexture*;

}
