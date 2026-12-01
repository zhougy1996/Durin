#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FSceneViewport;
	class IRendererModule;
	struct FSceneViewFamily;

	void BeginRenderingViewport(IRendererModule& Renderer, const std::shared_ptr<FSceneViewport>& Viewport, FSceneViewFamily Family);
}
