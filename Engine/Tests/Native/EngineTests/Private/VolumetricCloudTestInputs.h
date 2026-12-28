#pragma once

#include "RDG/RDG.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "SceneView.h"

namespace Durin::Tests
{
	struct FCloudTestInputs
	{
		FRendererRDGAllocator Allocator;
		FVolumetricCloudView Cloud;

		FCloudTestInputs(FRHITexture* Base, FRHITexture* Detail, FRHITexture* Weather, FRHISampler* Sampler)
			: Cloud{.BaseDensity = Base, .DetailDensity = Detail, .Weather = Weather,
				.DensitySampler = Sampler, .HistoryKey = 1} {}

		static auto Import(FRDGBuilder& Graph, FRHITexture* Texture, std::string_view Name) -> FRDGTextureRef
		{
			return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		}
	};
}
