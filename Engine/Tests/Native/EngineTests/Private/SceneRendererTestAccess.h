#pragma once

#include "Renderers/SceneRenderer.h"
#include "Renderers/SceneViewState.h"

namespace Durin
{
	struct FSceneViewStateOwnerTestAccess
	{
		static auto Make(
			FSceneViewStateId Id,
			FSceneViewStateOwner::FReleaseViewState Release
		)
			-> FSceneViewStateOwner
		{
			return FSceneViewStateOwner(Id, Release);
		}
	};

	struct FSceneRendererTestAccess
	{
		static auto FirstView(FSceneRenderer& Renderer) -> FViewInfo&
		{ return Renderer.Views.front(); }

		static auto GetFamilyPipelineState(const FSceneRenderer& Renderer) -> const FFamilyPipelineState&
		{ return Renderer.FamilyPipelineState; }

		static auto GatherLights(FSceneRenderer& Renderer) -> FSortedLightSetSceneInfo
		{
			FVisibilityTaskData Visibility;
			require(Renderer.LaunchVisibilityAndPrepareLights(Visibility));
			return std::move(Renderer.SortedLights);
		}
	};
}
