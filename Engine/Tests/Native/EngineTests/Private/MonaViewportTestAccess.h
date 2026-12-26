#pragma once

#include "Rendering/MonaRHIRenderer.h"

namespace Durin::Mona
{
	// Supply only the backend target. Publication and retirement use the renderer's lifecycle.
	struct FMonaViewportTestAccess
	{
		static auto Register(FMonaRHIRenderer& Renderer, const MWindow& Window, FViewportRHIRef Target,
			FIntPoint Extent = {640, 480}, EViewportPresentationPolicy Policy = EViewportPresentationPolicy::FramePaced)
			-> FMonaViewportResizeState&
		{
			return Renderer.RegisterViewport(Window, std::move(Target), Extent, false, Policy);
		}
	};
}
