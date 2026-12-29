#include "FLevelEditorToolkit.h"

#include "Panels/SceneViewportPanel.h"
#include "Settings/LevelEditorWorkspaceSettings.h"

namespace Durin::LevelEditor
{
	namespace
	{
		struct FViewportPreferences
		{
			float CameraSpeed = 5.0f;
			bool bOcclusionCulling = true;
			bool bGrid = true;
			bool bStatistics = false;
			FTransformGizmoSnapSettings Snap;
		};

		auto Capture(FSceneViewportPanel& Panel) -> FViewportPreferences
		{
			FViewportPreferences Values;
			Values.CameraSpeed = Panel.GetCameraMovementSpeed();
			Values.bOcclusionCulling = Panel.IsOcclusionCullingEnabled();
			Values.bGrid = Panel.IsGridVisible();
			Values.bStatistics = Panel.IsStatisticsVisible();
			if (const auto* Gizmo = Panel.GetTransformGizmo()) Values.Snap = Gizmo->GetSnapSettings();
			return Values;
		}

		auto Apply(FSceneViewportPanel& Panel, const FViewportPreferences& Values) -> void
		{
			Panel.SetCameraMovementSpeed(Values.CameraSpeed);
			Panel.SetOcclusionCullingEnabled(Values.bOcclusionCulling);
			Panel.SetGridVisible(Values.bGrid);
			Panel.SetStatisticsVisible(Values.bStatistics);
			if (auto* Gizmo = Panel.GetTransformGizmo()) Gizmo->GetSnapSettings() = Values.Snap;
		}
	}

	auto FLevelEditorToolkit::DescribeViewportPreferences(ISettingsForm& Form) -> void
	{
		if (!SceneViewportPanel) return Form.Note("The level viewport is unavailable.");
		const auto Current = Capture(*SceneViewportPanel);
		auto Edit = [this](auto Member) {
			return [this, Member](auto Value) {
				if (!SceneViewportPanel) return false;
				const auto Previous = Capture(*SceneViewportPanel);
				auto Next = Previous;
				if constexpr (std::is_invocable_v<decltype(Member), FViewportPreferences&>)
					Next.*Member = Value;
				else Next.Snap.*Member = Value;
				Apply(*SceneViewportPanel, Next);
				if (WorkspaceSettings.Save(SceneViewportPanel.get())) return true;
				Apply(*SceneViewportPanel, Previous);
				return false;
			};
		};
		Form.Section("Camera");
		Form.Number("Movement speed", Current.CameraSpeed,
			{.Min = 0.05, .Max = 10000, .Step = .25, .Precision = 2, .Presets = {1, 5, 10, 25}},
			Edit(&FViewportPreferences::CameraSpeed));
		Form.Section("Viewport");
		Form.Toggle("Occlusion culling", Current.bOcclusionCulling, Edit(&FViewportPreferences::bOcclusionCulling));
		Form.Toggle("Show world grid", Current.bGrid, Edit(&FViewportPreferences::bGrid));
		Form.Toggle("Show viewport statistics", Current.bStatistics, Edit(&FViewportPreferences::bStatistics));
		Form.Section("Snapping");
		Form.Note("Hold Ctrl while dragging for temporary snapping.");
		Form.Toggle("Enable snapping", Current.Snap.bEnabled, Edit(&FTransformGizmoSnapSettings::bEnabled));
		Form.Number("Translation step", Current.Snap.Translation,
			{.Min = .001, .Max = 10000, .Step = .05, .Precision = 3, .Presets = {.1, .5, 1, 5}},
			Edit(&FTransformGizmoSnapSettings::Translation));
		Form.Number("Rotation step (degrees)", Current.Snap.RotationDegrees,
			{.Min = .01, .Max = 360, .Step = 1, .Precision = 2, .Presets = {5, 15, 45, 90}},
			Edit(&FTransformGizmoSnapSettings::RotationDegrees));
		Form.Number("Scale step", Current.Snap.Scale,
			{.Min = .001, .Max = 100, .Step = .01, .Precision = 3, .Presets = {.01, .1, .25, .5}},
			Edit(&FTransformGizmoSnapSettings::Scale));
	}

	auto FLevelEditorToolkit::ResetViewportPreferences() -> bool
	{
		if (!SceneViewportPanel) return false;
		const auto Previous = Capture(*SceneViewportPanel);
		Apply(*SceneViewportPanel, FViewportPreferences{});
		if (WorkspaceSettings.Save(SceneViewportPanel.get())) return true;
		Apply(*SceneViewportPanel, Previous);
		return false;
	}
}
