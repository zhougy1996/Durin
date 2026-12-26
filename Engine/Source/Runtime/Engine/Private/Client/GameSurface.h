#pragma once

#include "CoreMinimal.h"
#include "Client/GameLayerHost.h"
#include "Input/MenuGamepad.h"
#include "Rendering/MonaOverlay.h"
#include "Rendering/MonaArtworkAtlas.h"

namespace Durin
{
	class FSceneViewport;

	class FGameSurface final : public FGameLayerHost
	{
	public:
		using FGameLayerHost::FGameLayerHost;
		auto IsReady() const -> bool { return Renderer.IsReady(); }
		auto Update(float Delta) -> void;
		auto Retire() -> void;
		auto Prepare(const std::shared_ptr<FSceneViewport>& Viewport) -> Mona::FOverlayDraw;

	private:
		std::weak_ptr<FSceneViewport> Target;
		uint64 Generation = 0;
		Mona::FOverlayRenderer Renderer;
		Mona::FArtworkAtlas Atlas;
		std::shared_ptr<FViewportOutputReceipt> Presented;
		FMenuNavigation Navigation;
	};
}
