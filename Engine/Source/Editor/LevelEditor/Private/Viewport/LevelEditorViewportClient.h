#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
namespace Durin { class DEditorEngine; }

#include "Client/ViewportClient.h"
#include "SceneViewProjection.h"
#include "Viewport/TransformGizmo.h"
#include "Viewport/ViewportCameraTransform.h"
#include "LevelEditorCustomizations.h"
#include "LevelEditorViewportPicking.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DLevel;
}

namespace Durin::LevelEditor
{
	class IViewportPickingBackend;
	class FViewportPickingService;

	// Builds the editor scene view and coordinates navigation, picking, and gizmos.
	class FLevelEditorViewportClient final : public FViewportClient
	{
	public:
		TWeakObjectPtr<DEditorEngine> EditorOwner;
		static constexpr float DefaultNearClip = static_cast<float>(SceneViewProjection::DefaultPerspectiveNearClip);
		static constexpr float DefaultFarClip = static_cast<float>(SceneViewProjection::DefaultPerspectiveFarClip);
		static constexpr float DefaultViewFadeStart = static_cast<float>(SceneViewProjection::DefaultViewFadeStart);
		static constexpr float DefaultViewRenderDistance = static_cast<float>(SceneViewProjection::DefaultViewRenderDistance);

		FLevelEditorViewportClient();
		~FLevelEditorViewportClient() override;
		auto SetEditorOwner(DEditorEngine* Editor) -> void;
		auto CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool override;
		// Builds projection state without traversing the level or appending editor overlays.
		auto FillCameraOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& Options) const -> bool;
		auto BuildViewMatrices(uint32 Width, uint32 Height, FSceneView& OutView) const -> bool;
		// Captures the final editor view for reuse by rendering in the current logic frame.
		auto PrepareSceneView(DLevel* Level, uint32 Width, uint32 Height) -> void;
		// Matches the renderer's minimum-size and ceiling policy for logical widget extents.
		static auto ResolveViewportExtent(const FVector2f& ViewportSize, uint32& OutWidth, uint32& OutHeight) -> bool;
		auto Update(DLevel* Level, AActor* SelectedActor, const FLevelEditorViewportInput& Input) -> void;
		auto ResetNavigation() -> void;
		auto InitializeForLevel(DLevel* Level, const FLevelViewportCameraState* SavedState = nullptr) -> void;
		auto GetViewMatrix() const -> FMatrix { return CameraTransform.GetViewMatrix(); }
		auto GetCameraTransform() const -> const FViewportCameraTransform& { return CameraTransform; }
		auto GetMovementSpeed() const -> float { return MovementSpeed; }
		auto SetMovementSpeed(float Speed) -> void;
		auto SetCameraLocation(const FVector3& WorldLocation) -> void;
		auto MoveCameraLocal(const FVector3& LocalDelta) -> void;
		auto IsFlyNavigating() const -> bool { return bFlyNavigation; }
		auto GetCurrentLevel() const -> DLevel* { return CurrentLevel; }
		auto BuildPickingRay(const FVector2f& ViewportPosition, const FVector2f& ViewportSize, FVector3& OutOrigin, FVector3& OutDirection) const -> bool;
		auto PickViewport(DLevel* Level, const FSceneView& View, const FVector2f& ViewportPosition,
			EViewportPickLayer Layers = EViewportPickLayer::SceneGeometry | EViewportPickLayer::EditorVisualization) -> FViewportPickResult;
		auto SetPickingBackendForTesting(std::unique_ptr<IViewportPickingBackend> Backend) -> void;
		auto UpdateHoveredVisualization(DLevel* Level, const FVector2f& ViewportPosition, const FVector2f& ViewportSize) -> void;
		auto UpdateHoveredVisualizationWithView(DLevel* Level, const FSceneView& View, const FVector2f& ViewportPosition) -> void;
		auto ProjectWorldToViewport(const FVector3& WorldPosition, const FVector2f& ViewportSize, FVector2f& OutPosition) const -> bool;
		auto SetSelectedActors(const std::vector<TObjectPtr<AActor>>& Actors, AActor* PrimaryActor) -> void;
		auto SetSelectedComponent(DActorComponent* Component, const std::vector<FEditorSubElementSelection>& Elements) -> void;
		auto FocusActor(const AActor* Actor) -> void;
		auto FocusLocation(const FVector3& WorldLocation) -> void;
		auto GetTransformGizmo() -> DTransformGizmo& { return *TransformGizmo.Get(); }
		auto GetTransformGizmo() const -> const DTransformGizmo& { return *TransformGizmo.Get(); }
		auto IsGridVisible() const -> bool { return bShowGrid; }
		auto SetGridVisible(bool bVisible) -> void;
		auto GetNearClip() const -> float { return NearClip; }
		auto GetFarClip() const -> float { return FarClip; }
		auto GetViewFadeStart() const -> float { return ViewFadeStart; }
		auto GetViewRenderDistance() const -> float { return ViewRenderDistance; }
		auto SetClipDistances(float InNearClip, float InFarClip) -> void;
		auto SetViewDistance(float InFadeStart, float InRenderDistance) -> void;
		auto ResetViewDistances() -> void;

	private:
		// Caches camera and overlay inputs for rendering and visualization data for hit testing.
		struct FPreparedSceneView
		{
			FSceneViewParameters Parameters;
			FEditorVisualizationCollector Visualizations;
			TWeakObjectPtr<DLevel> Level;
			uint64 FrameNumber = 0;
			uint32 Width = 0;
			uint32 Height = 0;
			bool bReadyForRender = false;
		};

		auto BuildCompleteSceneView(DLevel* Level, uint32 Width, uint32 Height,
			FSceneViewInitOptions& Options, FPreparedSceneView& OutFrame) const -> bool;
		auto PopulateEditorOverlays(DLevel* Level, const FSceneView& View, FEditorVisualizationCollector& Collector) const -> void;
		auto AppendSelectionBounds(FSceneView& View) const -> void;
		auto ResetFlyMotion() -> void;
		auto InvalidatePreparedSceneView(bool bDiscardInteractionData = false) -> void;

		FViewportCameraTransform CameraTransform;
		DLevel* CurrentLevel = nullptr;
		std::vector<TObjectPtr<AActor>> SelectedActors;
		TObjectPtr<AActor> PrimarySelectedActor;
		TWeakObjectPtr<DActorComponent> SelectedComponent;
		std::vector<FEditorSubElementSelection> SelectedSubElements;
		FEditorVisualizationHit HoveredVisualization;
		// Perspective values are stored in degrees and world-space distance units.
		float FieldOfViewDegrees = 60.0f;
		float NearClip = DefaultNearClip;
		float FarClip = DefaultFarClip;
		float ViewFadeStart = DefaultViewFadeStart;
		float ViewRenderDistance = DefaultViewRenderDistance;
		float MovementSpeed = 5.0f;
		FVector2f FlyLookVelocity{0.0f};
		FVector3 FlyMovementVelocity{0.0};
		bool bShowGrid = true;
		bool bRightMouseNavigation = false;
		bool bFlyNavigation = false;
		bool bOrbitNavigation = false;
		bool bPanNavigation = false;
		TStrongObjectPtr<DTransformGizmo> TransformGizmo;
		mutable FPreparedSceneView PreparedSceneView;
		std::unique_ptr<FViewportPickingService> PickingService;
	};
}
