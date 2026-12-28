#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Editor/PlayWorldCommands.h"

#include "Viewport/CombinedTransformGizmo.h"
#include "EditorModeManager.h"
#include "Widgets/MWidget.h"
#include "Console/ConsoleCommand.h"

namespace Durin
{
	class MWindow;
	class FSceneViewport;
	struct FAssetData;
	class AActor;
	class DLevel;
	struct FSceneViewportStatisticsSnapshot;
	struct FSceneViewportRenderGraphSnapshot;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorContext;
	struct FLevelEditorCommands;
	class FCameraPreviewViewportClient;
	class FLevelEditorViewportClient;
	struct FLevelViewportCameraState;
	class MCameraPreview;
	class MLevelViewport;
	class MLevelViewportPane;
	class FViewportRenderOptions;
	struct FLevelEditorViewportInput;

	// Owns the level viewport, camera clients, toolbar, and play embedding state.
	class FSceneViewportPanel final
	{
	public:
		FSceneViewportPanel(ILevelEditor& InLevelEditor, FLevelEditorContext& Context,
			const std::shared_ptr<const FLevelEditorCommands>& InCommands, std::function<bool()> FinishEdits);
		auto ActivateEditMode(std::string_view Id) -> bool;
		void EndModeTransform(const DEdMode& Mode, bool bDeactivating);
		auto CancelTransform() -> bool;
		auto GetPlayCommands() -> FPlayWorldCommands& { return PlayCommands; }
		~FSceneViewportPanel();

		auto Content() -> std::shared_ptr<MWidget>;
		auto Tick(FLevelEditorContext& Context) -> void;
		auto Focus() -> void;

		auto CaptureCameraState(DLevel* Level, FLevelViewportCameraState& OutState) const -> bool;
		auto RestoreCameraState(DLevel* Level, const FLevelViewportCameraState* State) -> void;
		auto PrepareForLevelChange(std::string& Error) -> bool;
		auto GetTransformGizmo() -> DCombinedTransformGizmo*;
		auto GetTransformGizmo() const -> const DCombinedTransformGizmo*;
		auto GetEditModeManager() -> FEditorModeTools& { return EditModeManager; }
		auto IsOcclusionCullingEnabled() const -> bool;
		auto SetOcclusionCullingEnabled(bool bEnabled) -> void;
		auto IsGridVisible() const -> bool;
		auto SetGridVisible(bool bVisible) -> void;
		auto GetCameraMovementSpeed() const -> float;
		auto SetCameraMovementSpeed(float Speed) -> void;
		auto IsRendering() const -> bool { return DisplayWindow && !DisplayWindow->expired(); }
		auto IsStatisticsVisible() const -> bool { return bShowStatistics; }
		auto SetStatisticsVisible(bool bVisible) -> void { bShowStatistics = bVisible; }
		auto SetOpenRenderingDiagnostics(std::function<void()> Callback) -> void
		{
			OpenRenderingDiagnostics = std::move(Callback);
		}
		auto RequestRenderStatisticsSnapshot() const
			-> FSceneViewportStatisticsSnapshot;
		auto GetRenderGraphSnapshot() const
			-> FSceneViewportRenderGraphSnapshot;
		auto RequestRenderGraphCapture() -> void;
		auto FocusActor(const AActor* Actor) -> void;

	private:
		auto FinalizeViewportFrame(FLevelEditorContext& Context) -> void;
		auto InvalidatePresentation() -> void;
		auto PlaceAssets(FLevelEditorContext& Context, std::vector<FAssetData> Assets, FVector2f Size, FVector2f Position) -> void;
		auto PreparePlayRequest(FLevelEditorContext& Context, const std::function<bool()>& FinishEdits, FPlayRequest& Request) const -> bool;
		auto UpdateCameraPreview(FLevelEditorContext& Context) -> void;
		auto ApplyInput(FLevelEditorContext& Context, FLevelEditorViewportInput Input) -> void;
		auto RegisterViewportConsoleCommands() -> void;

		ILevelEditor& LevelEditor;
		TWeakObjectPtr<DEditorEngine> EditorOwner;
		std::unique_ptr<FLevelEditorViewportClient> ViewportClient;
		std::shared_ptr<MLevelViewport> ViewportWidget;
		std::shared_ptr<MLevelViewportPane> Pane;
		std::shared_ptr<FViewportRenderOptions> RenderOptionsView;
		// An expired host still needs one suspension pass. Empty means already suspended.
		std::optional<std::weak_ptr<MWindow>> DisplayWindow;
		std::shared_ptr<FSceneViewport> SceneViewport;
		std::unique_ptr<FCameraPreviewViewportClient> CameraPreviewViewportClient;
		std::shared_ptr<MCameraPreview> CameraPreviewViewportWidget;
		std::shared_ptr<FSceneViewport> CameraPreviewSceneViewport;
		FEditorModeTools& EditModeManager;
		FPlayWorldCommands PlayCommands;
		bool bShowStatistics = false;
		std::function<void()> OpenRenderingDiagnostics;
		std::vector<FConsoleCommandHandle> ViewportConsoleCommandHandles;
	};
} // namespace Durin::LevelEditor
