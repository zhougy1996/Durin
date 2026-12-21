#pragma once

#include "RDG/RDG.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneView.h"

namespace Durin::Tests
{
	struct FCloudTestInputs
	{
		FRendererResourceCoordinator Coordinator;
		FRendererRDGAllocator Allocator{Coordinator};
		FPreparedVolumetricCloud Cloud;
		FResolvedVolumetricCloud Resolved;

		FCloudTestInputs(FRHITexture* Base, FRHITexture* Detail, FRHITexture* Weather, FRHISampler* Sampler)
			: Cloud{.Textures = {Base, Detail, Weather}, .HistoryKey = 1}, Resolved{Sampler, Weather} {}

		static auto Import(FRDGBuilder& Graph, FRHITexture* Texture, std::string_view Name) -> FRDGTextureRef
		{
			return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		}

		auto ImportDensity(FRDGBuilder& Graph) const -> FCloudDensityInputs
		{
			return {Import(Graph, Cloud.Textures.BaseDensity, "BaseDensity"),
				Import(Graph, Cloud.Textures.DetailDensity, "DetailDensity"),
				Import(Graph, Resolved.Weather, "Weather")};
		}
	};
}
