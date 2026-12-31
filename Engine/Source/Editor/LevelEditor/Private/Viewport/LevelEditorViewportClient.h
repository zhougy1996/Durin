#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"

#include "Framework/Commands/UICommandList.h"
#include "Client/ViewportClient.h"
#include "BufferVisualizationCapture.h"
#include "SceneViewProjection.h"
#include "Viewport/TransformGizmo.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "Viewport/ViewportCameraTransform.h"
#include "LevelEditorCustomizations.h"
#include "LevelEditorViewportPicking.h"
#include "WorldPartition/WorldPartitionDebug.h"

namespace Durin
{
	class DEditorEngine;
	class DSceneComponent;
	class DTransactor;
	class FScopedTransaction;
	class AActor;
	class DActorComponent;
	class DLevel;
}

namespace Durin::LevelEditor
{
	class FEditorModeTools;
	struct FLevelEditorCommands;
	class FViewportPickingService;

	// Builds the editor scene view and coordinates navigation, picking, and gizmos.
	class FLevelEditorViewportClient final : public FViewportClient
	{
	public:
		TWeakObjectPtr<DEditorEngine> EditorOwner;
		auto BindCommands(const std::shared_ptr<const FLevelEditorCommands>& InCommands) -> void;
		auto GetCommands() const { return Commands.lock(); }
		auto GetGizmoActions() const -> std::weak_ptr<const FUICommandList> { return GizmoActions; }
		auto TryGizmoCommand(const std::shared_ptr<const FUICommandInfo>& Command) -> bool;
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
		auto CalcSceneViewFamily(uint32 Width, uint32 Height, const FSceneViewport* Viewport, FSceneViewFamily& Family) const -> bool override;
		// Matches the renderer's minimum-size and ceiling policy for logical widget extents.
		static auto ResolveViewportExtent(const FVector2f& ViewportSize, uint32& OutWidth, uint32& OutHeight) -> bool;
		void ProcessInput(ILevelEditor& Host, FEditorModeTools& Modes, DTransactor* Transactions,
			FLevelEditorViewportInput& Input, uint32 Width, uint32 Height);
		auto Update(DLevel* Level, AActor* SelectedActor, const FLevelEditorViewportInput& Input) -> void;
		bool ChangeBufferVisualizationMode(FName Name);
		bool IsBufferVisualizationModeSelected(FName Name) const;
		std::string_view GetCurrentBufferVisualizationModeDisplayName() const;
		void ExitBufferVisualization();
		void ExportBuffers(EBufferCaptureOutput Output);
		auto InspectBuffer(FName Name, FIntPoint Pixel) -> std::shared_ptr<FBufferVisualizationCapture>;
		void UpdateBufferCapture(uint32 Width, uint32 Height);
		void CancelBufferCapture();
		bool IsCapturingBuffers() const { return PendingCapture != nullptr; }
		const std::string& GetBufferCaptureStatus() const { return CaptureStatus; }
		auto ResetNavigation() -> void;
		auto InitializeForLevel(DLevel* Level, const FLevelViewportCameraState* SavedState = nullptr) -> void;
		auto GetViewMatrix() const -> FMatrix { return CameraTransform.GetViewMatrix(); }
		auto GetCameraTransform() const -> const FViewportCameraTransform& { return CameraTransform; }
		auto GetMovementSpeed() const -> float { return MovementSpeed; }
		auto SetMovementSpeed(float Speed) -> void;
		auto SetCameraPose(const FVector3& Location, const FQuat& Rotation) -> void;
		auto SetCameraLocation(const FVector3& WorldLocation) -> void;
		auto MoveCameraLocal(const FVector3& LocalDelta) -> void;
		auto IsFlyNavigating() const -> bool { return bFlyNavigation; }
		auto GetCurrentLevel() const -> DLevel* { return CurrentLevel; }
		auto BuildPickingRay(const FVector2f& ViewportPosition, const FVector2f& ViewportSize, FVector3& OutOrigin, FVector3& OutDirection) const -> bool;
		auto PickViewport(DLevel* Level, const FSceneView& View, const FVector2f& ViewportPosition,
			EViewportPickLayer Layers = EViewportPickLayer::SceneGeometry | EViewportPickLayer::EditorVisualization) -> FViewportPickResult;
		auto UpdateHoveredVisualization(DLevel* Level, const FVector2f& ViewportPosition, const FVector2f& ViewportSize) -> void;
		auto UpdateHoveredVisualizationWithView(DLevel* Level, const FSceneView& View, const FVector2f& ViewportPosition) -> void;
		auto ProjectWorldToViewport(const FVector3& WorldPosition, const FVector2f& ViewportSize, FVector2f& OutPosition) const -> bool;
		auto SetSelectedActors(const std::vector<TObjectPtr<AActor>>& Actors, AActor* PrimaryActor) -> void;
		auto SetSelectedComponent(DActorComponent* Component, const std::vector<FEditorSubElementSelection>& Elements) -> void;
		auto FocusActor(const AActor* Actor) -> void;
		auto FocusLocation(const FVector3& WorldLocation) -> void;
		// Returns whether this sample was consumed. Hover alone does not capture input.
		bool UpdateTransform(ILevelEditor& Editor, const FSceneView& View, const FLevelEditorViewportInput& Input,
			DTransactor* Transactions, const IComponentVisualizerInteraction* Interaction = nullptr);
		void EndModeTransform(bool bCancel);
		auto GetTransformGizmo() -> FTransformGizmo& { return TransformGizmo; }
		auto GetTransformGizmo() const -> const FTransformGizmo& { return TransformGizmo; }
		auto IsGPUInstanceCullingEnabled() const -> bool { return bGPUInstanceCulling; }
		auto SetGPUInstanceCullingEnabled(bool bEnabled) -> void { bGPUInstanceCulling = bEnabled; }
		bool bShowPartitionPreview = false;
		void UpdatePartitionPreview();
		auto GetPartitionLabel() const -> const std::string& { return PartitionPreview.Label; }
		auto IsGridVisible() const -> bool { return bShowGrid; }
		auto SetGridVisible(bool bVisible) -> void;
		auto IsFullCameraFrustumVisible() const -> bool { return bShowFullCameraFrustum; }
		auto SetFullCameraFrustumVisible(bool bVisible) -> void;
		auto GetNearClip() const -> float { return NearClip; }
		auto GetFarClip() const -> float { return FarClip; }
		auto GetViewFadeStart() const -> float { return ViewFadeStart; }
		auto GetViewRenderDistance() const -> float { return ViewRenderDistance; }
		auto SetClipDistances(float InNearClip, float InFarClip) -> void;
		auto SetViewDistance(float InFadeStart, float InRenderDistance) -> void;
		auto ResetViewDistances() -> void;

	private:
		struct FActorTransform
		{
			TWeakObjectPtr<DSceneComponent> Root;
			FTransform Relative;
		};
		std::vector<FActorTransform> DraggedActors;
		std::unique_ptr<IComponentVisualizerDrag> VisualizerDrag;
		std::unique_ptr<FScopedTransaction> TransformTransaction;
		bool bUpdatingTransform = false;
		void FinishTransform(bool bCancel);
		bool ApplyActorTransform();
		bool UpdateTransformHandles(ILevelEditor& Editor, const FSceneView& View, const FLevelEditorViewportInput& Input,
			DTransactor* Transactions, const IComponentVisualizerInteraction* Interaction);

		std::weak_ptr<const FLevelEditorCommands> Commands;
		std::shared_ptr<FUICommandList> GizmoActions;
		std::shared_ptr<FBufferVisualizationCapture> PendingCapture;
		FIntPoint CaptureExtent{};
		std::string CaptureStatus;
		class FOverlayExtension;
		std::shared_ptr<FOverlayExtension> OverlayExtension;
		auto AppendEditorOverlays(FSceneView& View) const -> void;
		auto CollectVisualizations(DLevel* Level, const FSceneView& View) const -> void;
		auto GetInteractionVisualizations(DLevel* Level, const FSceneView& View) const -> const FEditorVisualizationCollector&;
		auto PopulateEditorOverlays(DLevel* Level, const FSceneView& View, FEditorVisualizationCollector& Collector) const -> void;
		auto AppendSelectionBounds(FSceneView& View) const -> void;
		auto ResetFlyMotion() -> void;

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
		bool bGPUInstanceCulling = false;
		bool bShowGrid = true;
		bool bShowFullCameraFrustum = false;
		FWorldPartitionPreview PartitionPreview;
		std::optional<uint64> PreviewTransaction;
		bool bRightMouseNavigation = false;
		bool bFlyNavigation = false;
		bool bOrbitNavigation = false;
		bool bPanNavigation = false;
		FTransformGizmo TransformGizmo;
		mutable FEditorVisualizationCollector Visualizations;
		mutable TWeakObjectPtr<DLevel> VisualizationLevel;
		mutable FSceneViewRect VisualizationRect{};
		mutable FMatrix VisualizationProjection{1.0};
		friend struct FViewportPickingTestAccess;
		std::unique_ptr<FViewportPickingService> PickingService;
	};
}
