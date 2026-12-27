#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	struct FRendererResources;
	class FRDGBuilder;
	struct FSkyLightingGeneration;

	struct FSceneEnvironmentInputs final
	{
		FRDGBufferSRVRef IrradianceSH = nullptr;
		FRDGTextureParameter Prefiltered;
		FRDGTextureParameter BrdfLut;
		FRHISampler* Sampler = nullptr;
	};

	auto ImportSceneEnvironment(FRDGBuilder& Graph, const FSkyLightingGeneration* Environment,
		FRendererResources& Resources, FRHITexture* BrdfLut) -> FSceneEnvironmentInputs;
}
