#pragma once

#include "Renderers/SceneRenderer.h"

namespace Durin
{
	struct FSceneRendererTestAccess
	{
		static auto FirstView(FSceneRenderer& Renderer) -> FViewInfo&
		{ return Renderer.Views.front(); }

		static auto GetFamilyPipelineState(const FSceneRenderer& Renderer) -> const FFamilyPipelineState&
		{ return Renderer.FamilyPipelineState; }
		static auto GetSortedLights(const FSceneRenderer& Renderer) -> const FSortedLightSetSceneInfo&
		{ return Renderer.SortedLights; }
		static auto GetViews(const FSceneRenderer& Renderer) -> std::span<const FViewInfo>
		{ return Renderer.Views; }

		static auto GatherLights(FSceneRenderer& Renderer) -> FSortedLightSetSceneInfo
		{
			Renderer.PrepareFamilyLights();
			return std::move(Renderer.SortedLights);
		}
	};
}
