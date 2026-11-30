#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FDefaultTextureResources;
	class FRDGBuilder;
	struct FSkyLightingGeneration;

	struct FSceneEnvironmentInputs final
	{
		std::optional<FRDGTextureParameter> Irradiance;
		std::optional<FRDGTextureParameter> Prefiltered;
		std::optional<FRDGTextureParameter> BrdfLut;
		FRHISampler* Sampler = nullptr;
	};

	auto ImportSceneEnvironment(FRDGBuilder& Graph, const FSkyLightingGeneration* Environment,
		const FDefaultTextureResources& Defaults) -> FSceneEnvironmentInputs;
}
