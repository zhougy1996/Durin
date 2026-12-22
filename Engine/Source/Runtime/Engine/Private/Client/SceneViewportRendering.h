#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaOverlay.h"

namespace Durin
{
	class FSceneViewport;
	class IRendererModule;
	struct FSceneViewFamily;

	void BeginRenderingViewport(IRendererModule& Renderer, const std::shared_ptr<FSceneViewport>& Viewport,
		FSceneViewFamily Family, Mona::FOverlayDraw Overlay);
}
