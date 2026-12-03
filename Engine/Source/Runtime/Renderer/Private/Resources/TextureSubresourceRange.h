#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

namespace Durin
{
	inline auto GetFullTextureSubresourceRange(const FRHITexture& Texture) -> FRHITextureSubresourceRange
	{
		return {GetTextureAspects(Texture.GetFormat()), 0, Texture.GetNumMips(), 0, Texture.GetArraySize()};
	}
}
