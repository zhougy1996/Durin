#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneEnvironment.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/DeferredLighting.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FViewInfo;

	RENDERER_API auto CreateDeferredEnvironmentParameters(FRDGBuilder& Graph, const FSceneEnvironmentInputs& Inputs) -> FDeferredEnvironmentParameters;
	auto CreateDeferredShadowParameters(FRDGBuilder& Graph, FRDGTextureRef Texture, FRHISampler* Sampler) -> FDeferredShadowParameters;
	RENDERER_API auto CreateDeferredGBufferSRVs(FRDGBuilder& Graph, const FGBufferTextures& Textures, FRDGTextureRef Depth) -> FDeferredGBufferParameters;
	struct FRendererResources;
	auto SetupDeferredLightingInputs(FRDGBuilder& Graph, const FViewInfo& View,
		const FAmbientOcclusionGraphOutput& AO, FRendererResources& Resources,
		FDeferredDirectionalLightingPassResources& Output) -> void;
} // namespace Durin
