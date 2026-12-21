#pragma once

#include "CoreMinimal.h"

#include "LevelEditorViewportPicking.h"
#include "HitProxy.h"
#include "Delegates/Delegate.h"

#include <stop_token>

namespace Durin
{
	class FSceneInterface;
	class DPrimitiveComponent;
}

namespace Durin::LevelEditor
{
	class FEditorVisualizationCollector;

	// Resolves a backend token through the map's weak identity table.
	struct FViewportPickingTarget
	{
		uint32 Token = 0;
		FPrimitiveComponentId PrimitiveId = InvalidPrimitiveComponentId;
		TWeakObjectPtr<AActor> Actor;
		TWeakObjectPtr<DActorComponent> Component;
		EViewportPickHitKind Kind = EViewportPickHitKind::SceneGeometry;
		FEditorSubElementSelection Element;
	};

	// Produces immutable CPU maps from numeric render inputs; identities and sampling stay in the service.
	class IViewportPickingBackend
	{
	public:
		virtual ~IViewportPickingBackend() = default;
		virtual auto GetHitProxyMap(FSceneInterface* Scene, FHitProxyRenderRequest Request) -> std::shared_ptr<const FHitProxyMap> = 0;
	};

	// Owns the viewport cache scope and resolves immediate tokens through weak identities.
	class FViewportPickingService final
	{
	public:
		explicit FViewportPickingService(std::function<void()> InInvalidateOverlays = {});
		~FViewportPickingService();
		auto SetLevel(DLevel* Level) -> void;
		auto Pick(const FViewportPickRequest& Request, const std::function<const FEditorVisualizationCollector&()>& Collect) -> FViewportPickResult;
		auto SetBackendForTesting(std::unique_ptr<IViewportPickingBackend> InBackend) -> void;
		auto InvalidateHitProxies() -> void;
	private:
		struct FPickingView
		{
			FSceneViewRect Rect;
			FMatrix ViewProjection;
			FVector3 Location;
			double Time, FadeStart, RenderDistance;
			EViewVisibilityMode Visibility;
			EViewLODMode LOD;
			EViewportPickLayer Layers;
			auto operator==(const FPickingView&) const -> bool = default;
		};
		FPickingView CachedView{};
		std::shared_ptr<const FHitProxyMap> CachedMap;
		std::vector<FViewportPickingTarget> CachedTargets;
		std::function<void()> InvalidateOverlays;
		FDelegateHandle RedrawHandle, PropertyHandle, CompileHandle;
		auto Resolve(DLevel* Level, const std::vector<FViewportPickingTarget>& Targets,
			uint32 Token, double Distance) const -> FViewportPickResult;
		auto ValidateHit(DLevel* Level, const FViewportPickHit& Hit) const -> bool;
		std::unique_ptr<IViewportPickingBackend> Backend;
		TWeakObjectPtr<DLevel> CurrentLevel;
		FDelegateHandle InvalidateHitProxiesHandle;
		std::stop_source PendingHitProxyReads;
	};
} // namespace Durin::LevelEditor
