#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "SceneView.h"

namespace Durin
{
	class FSceneViewport;
	struct FSceneViewFamily;

	// Owns persistent view policy and builds transient render snapshots for one viewport.
	class FViewportClient
	{
	public:
		FViewportClient() = default;
		virtual ~FViewportClient() = default;
		ENGINE_API auto CalcSceneView(uint32 Width, uint32 Height, FSceneView& OutView) const -> bool;
		ENGINE_API virtual auto CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool;

		// Add the client's camera to Family. Split-screen clients share the pending viewport cut across their views.
		// A client without a camera leaves Family empty for the host's fallback.
		ENGINE_API virtual auto CalcSceneViewFamily(uint32 Width, uint32 Height, const FSceneViewport* Viewport, FSceneViewFamily& Family) const -> bool;

		auto GetViewSettings() const -> const FSceneViewSettings& { return ViewSettings; }
		void SetViewSettings(const FSceneViewSettings& InSettings) { ViewSettings = InSettings; }

	private:
		FSceneViewSettings ViewSettings;
	};
}
