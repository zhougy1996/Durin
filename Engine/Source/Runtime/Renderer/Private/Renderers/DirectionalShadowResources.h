#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RHIResources.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneVisibility.h"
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

	struct FResolvedDirectionalShadow
	{
		FDirectionalShadowTarget Target;
		struct FCascade
		{
			std::vector<FShadowCasterPacket> Casters;
			FRDGPassHandle DepthPass;
			FMeshDrawCommandPassSet Passes;
		};
		std::vector<FCascade> Cascades;
		auto IsEnabled() const -> bool { return Target.Depth != nullptr; }
	};
} // namespace Durin
