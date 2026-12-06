#pragma once

#include "RHIResources.h"

namespace Durin::RDGPrivate
{
	auto GetOrCreateShaderTextureView(FRHITextureViewCache& Cache, FRHITexture* Texture,
		const FRHITextureSubresourceRange& Range, ERHITextureViewUsage Usage) -> FTextureViewRHIRef;
}
