#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "Renderers/ShadowMapLayout.h"

namespace Durin
{
	// Keep the exact allocation selected for this shadow alive through graph setup.
	struct FDirectionalShadowTarget
	{
		FDirectionalShadowMapLayout Layout;
		FTextureRHIRef Depth;
		std::shared_ptr<FRHITextureViewCache> Views;
		FSamplerRHIRef Sampler;
	};
} // namespace Durin
