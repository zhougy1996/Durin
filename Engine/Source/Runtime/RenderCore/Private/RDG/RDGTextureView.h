#pragma once

#include "RHIResources.h"

namespace Durin::RDGPrivate
{
	auto GetOrCreateShaderTextureView(FRHICommandListBase& Commands, FRHITextureViewCache& Cache, FRHITexture* Texture,
		const FRHITextureSubresourceRange& Range, ERHITextureViewUsage Usage) -> TRefCountPtr<FRHIView>;
}
