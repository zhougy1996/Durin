#pragma once

#include "IRendererModule.h"

namespace Durin
{
	// Supplies a single test endpoint through normal World initialization.
	class FWorldSceneTestRenderer : public IRendererModule
	{
	public:
		explicit FWorldSceneTestRenderer(FScenePtr InScene) : Scene(std::move(InScene)) {}
		explicit FWorldSceneTestRenderer(FSceneInterface& Mock)
			: Scene(&Mock, FSceneDeleter([](FSceneInterface*) {})) {}

		auto CreateScene() -> FScenePtr override { return std::move(Scene); }
		auto CreateViewState() -> FSceneViewStateOwner override { return {}; }
		auto InvalidateViewState(FSceneViewStateId) -> void override {}
		auto InvalidateAllViewStates() -> void override {}
		auto RenderViewFamily_RenderThread(FRHICommandListImmediate&, const FSceneViewFamily&, FRHITexture*) -> FSceneViewFamilyResult override { return {}; }

	private:
		FScenePtr Scene;
	};
}
