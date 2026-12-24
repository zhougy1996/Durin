#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Editor/PlayWorldCommands.h"

#include "Panels/LevelEditorPanel.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "EditorModeManager.h"
#include "Widgets/MWidget.h"
#include "Console/ConsoleCommand.h"

struct ImVec2;

namespace Durin
{
	class MViewport;
	class FSceneViewport;
	class AActor;
	class DLevel;
	struct FSceneViewportStatisticsSnapshot;
	struct FSceneViewportRenderGraphSnapshot;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;
	class FCameraPreviewViewportClient;
	class FLevelEditorViewportClient;
	struct FLevelViewportCameraState;
	struct FViewportToolbarLayout;
	class FViewportToolbar;

	// Owns the level viewport, camera clients, toolbar, and play embedding state.
	class FSceneViewportPanel final : public ILevelEditorPanel
	{
	public:
		FSceneViewportPanel(ILevelEditor& InLevelEditor, FLevelEditorContext& Context,
			const std::shared_ptr<const FLevelEditorCommands>& InCommands, std::function<bool()> FinishEdits);
		auto ActivateEditMode(std::string_view Id) -> bool;
		void EndModeTransform(const DEdMode& Mode, bool bDeactivating);
		auto CancelTransform() -> bool;
		auto GetPlayCommands() -> FPlayWorldCommands& { return PlayCommands; }
		~FSceneViewportPanel() override;

		auto GetWindowName() const -> const char* override { return "Scene Viewport"; }
		auto Draw(FLevelEditorContext& Context) -> void override;

		auto IsViewportHovered() const -> bool { return bViewportHovered; }
		auto IsViewportFocused() const -> bool { return bViewportFocused; }
		auto CaptureCameraState(DLevel* Level, FLevelViewportCameraState& OutState) const -> bool;
		auto RestoreCameraState(DLevel* Level, const FLevelViewportCameraState* State) -> void;
		auto RequestInitialPresentation() -> void { SetOpen(true); bInitialPresentationRequested = true; }
		auto PrepareForLevelChange(std::string& Error) -> bool;
		auto FinalizeViewportFrame(FLevelEditorContext& Context) -> void;
		auto GetTransformGizmo() -> DCombinedTransformGizmo*;
		auto GetTransformGizmo() const -> const DCombinedTransformGizmo*;
		auto GetEditModeManager() -> FEditorModeTools& { return EditModeManager; }
		auto IsOcclusionCullingEnabled() const -> bool;
		auto SetOcclusionCullingEnabled(bool bEnabled) -> void;
		auto IsGridVisible() const -> bool;
		auto SetGridVisible(bool bVisible) -> void;
		auto GetCameraMovementSpeed() const -> float;
		auto SetCameraMovementSpeed(float Speed) -> void;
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
		auto PreparePlayRequest(FLevelEditorContext& Context, const std::function<bool()>& FinishEdits, FPlayRequest& Request) const -> bool;
		auto DrawCameraPreview(const ImVec2& ViewportMin, const ImVec2& ViewportMax) -> void;
		auto UpdateCameraPreview(FLevelEditorContext& Context) -> void;
		auto UpdateViewportSize() -> void;
		auto UpdateViewportInput(FLevelEditorContext& Context, const FViewportToolbarLayout& ToolbarLayout) -> void;
		auto RegisterViewportConsoleCommands() -> void;

		ILevelEditor& LevelEditor;
		TWeakObjectPtr<DEditorEngine> EditorOwner;
		std::unique_ptr<FLevelEditorViewportClient> ViewportClient;
		std::shared_ptr<MViewport> ViewportWidget;
		std::shared_ptr<FSceneViewport> SceneViewport;
		std::unique_ptr<FCameraPreviewViewportClient> CameraPreviewViewportClient;
		std::shared_ptr<MViewport> CameraPreviewViewportWidget;
		std::shared_ptr<FSceneViewport> CameraPreviewSceneViewport;
		std::unique_ptr<FViewportToolbar> ViewportToolbar;
		FEditorModeTools& EditModeManager;
		FPlayWorldCommands PlayCommands;
		bool bViewportHovered = false;
		bool bInitialPresentationRequested = false;
		bool bViewportFocused = false;
		bool bShowStatistics = false;
		std::function<void()> OpenRenderingDiagnostics;
		std::vector<FConsoleCommandHandle> ViewportConsoleCommandHandles;
	};
} // namespace Durin::LevelEditor
