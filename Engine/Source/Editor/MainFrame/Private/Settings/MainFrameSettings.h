#pragma once

#include "CoreMinimal.h"

namespace Durin { class DEngine; }

namespace Durin::MainFrame
{
	enum class EEditorColorTheme : uint8 { Dark, Light };

	// Persists main-window, appearance, and frame-pacing settings outside project settings.
	class FMainFrameSettings
	{
	public:
		auto Load() -> bool;
		auto Save() const -> bool;

		auto GetWindowWidth() const -> int32 { return WindowWidth; }
		auto GetWindowHeight() const -> int32 { return WindowHeight; }
		auto GetUIScale() const -> float { return UIScale; }
		auto GetColorTheme() const -> EEditorColorTheme { return ColorTheme; }
		auto IsWindowMaximized() const -> bool { return bWindowMaximized; }
		auto IsFrameRateLimited() const -> bool { return bLimitFrameRate; }
		auto SetLimitFrameRate(bool Enabled) -> void { bLimitFrameRate = Enabled; }
		auto GetEffectiveFrameRateLimit() const -> int32 { return bLimitFrameRate ? FrameRateLimit : 0; }
		auto GetFrameRateLimit() const -> int32 { return FrameRateLimit; }
		auto SetFrameRateLimit(int32 FPS) -> void { FrameRateLimit = std::max(1, FPS); }
		auto IsBackgroundFrameRateLimited() const -> bool { return bLimitBackgroundFrameRate; }
		auto SetLimitBackgroundFrameRate(bool bEnabled) -> void { bLimitBackgroundFrameRate = bEnabled; }
		auto GetBackgroundFrameRateLimit() const -> int32 { return BackgroundFrameRateLimit; }
		auto GetEffectiveBackgroundFrameRateLimit() const -> int32 { return bLimitBackgroundFrameRate ? BackgroundFrameRateLimit : 0; }
		auto SetBackgroundFrameRateLimit(int32 FPS) -> void { BackgroundFrameRateLimit = std::max(1, FPS); }
		auto IsVSyncEnabled() const -> bool { return bVSyncEnabled; }
		auto SetVSyncEnabled(bool bEnabled) -> void { bVSyncEnabled = bEnabled; }

		auto SetWindowSize(int32 Width, int32 Height) -> bool
		{
			if (Width <= 0 || Height <= 0 || (Width == WindowWidth && Height == WindowHeight)) return false;
			WindowWidth = Width;
			WindowHeight = Height;
			return true;
		}
		auto SetUIScale(float Scale) -> void { UIScale = std::clamp(Scale, 0.75f, 2.0f); }
		auto SetColorTheme(EEditorColorTheme Theme) -> void { ColorTheme = Theme; }
		auto SetWindowMaximized(bool bMaximized) -> bool { return std::exchange(bWindowMaximized, bMaximized) != bMaximized; }

	private:
		bool bWindowMaximized = true;
		bool bVSyncEnabled = true;
		bool bLimitFrameRate = false;
		int32 FrameRateLimit = 60;
		bool bLimitBackgroundFrameRate = true;
		int32 BackgroundFrameRateLimit = 30;
		int32 WindowWidth = 1280;
		int32 WindowHeight = 800;
		float UIScale = 1.0f;
		EEditorColorTheme ColorTheme = EEditorColorTheme::Dark;
	};

	auto ApplyAppearanceSettings(const FMainFrameSettings& Settings) -> void;

	// Applies the persisted presentation policy at startup, on edits, and on reset.
	auto ApplyDisplaySettings(const FMainFrameSettings& Settings, DEngine* Engine) -> void;
}
