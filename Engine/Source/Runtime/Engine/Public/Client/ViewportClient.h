#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "SceneView.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class FMaterialRenderProxy;
	class DMaterialInterface;
	class FSceneViewport;
	struct FSceneViewFamily;

	// Owns persistent view policy and builds transient render snapshots for one viewport.
	class FViewportClient
	{
	public:
		FViewportClient() = default;
		ENGINE_API FViewportClient(const FViewportClient& Other);
		ENGINE_API FViewportClient& operator=(const FViewportClient& Other);
		ENGINE_API virtual ~FViewportClient();
		ENGINE_API auto CalcSceneView(uint32 Width, uint32 Height, FSceneView& OutView) const -> bool;
		ENGINE_API virtual auto CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool;

		// Add the client's camera to Family. Split-screen clients share the pending viewport cut across their views.
		// A client without a camera leaves Family empty for the host's fallback.
		ENGINE_API virtual auto CalcSceneViewFamily(uint32 Width, uint32 Height, const FSceneViewport* Viewport, FSceneViewFamily& Family) const -> bool;

		ENGINE_API auto SetPostProcessMaterial(DMaterialInterface* Material) -> void;
		ENGINE_API auto SetPostProcessMaterial(DMaterialInterface* Material, TRefCountPtr<FMaterialRenderProxy> Proxy) -> void;

		auto GetViewSettings() const -> const FSceneViewSettings& { return ViewSettings; }
		ENGINE_API auto SetViewSettings(const FSceneViewSettings& InSettings) -> void;

	private:
		void SetViewMaterials(std::vector<FPostProcessMaterialNode> Nodes);
		FSceneViewSettings ViewSettings;
		TStrongObjectPtr<DMaterialInterface> PostProcessMaterial;
	};
}
