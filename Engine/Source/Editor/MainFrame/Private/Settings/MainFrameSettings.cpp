#include "Settings/MainFrameSettings.h"

#include "Application/GenericApplication.h"
#include "Engine/Engine.h"
#include "EditorStyle.h"
#include "Mona.h"
#include "Misc/Paths.h"
#include "Rendering/MonaRenderer.h"
#include "Yaml/Yaml.h"

namespace Durin::MainFrame
{
	namespace
	{
		// Keep the persisted filename compatible with existing editor settings.
		constexpr const char* MainFrameSettingsFileName = "EditorHostSettings.yaml";

		auto LoadDisplaySettings(const FYamlNodeView& Display, FMainFrameSettings& Settings) -> void
		{
			Settings.SetDisplaySettings(
				static_cast<int32>(Display.GetView("WindowWidth").GetInt(Settings.GetWindowWidth())),
				static_cast<int32>(Display.GetView("WindowHeight").GetInt(Settings.GetWindowHeight())),
				static_cast<float>(Display.GetView("UIScale").GetDouble(Settings.GetUIScale()))
			);
			Settings.SetColorTheme(Display.GetView("ColorTheme").GetString("Dark") == "Light"
				? MonaImGui::EColorTheme::Light : MonaImGui::EColorTheme::Dark);
			Settings.SetWindowMaximized(Display.GetView("WindowMaximized").GetBool(true));
			Settings.SetFrameRateLimit(static_cast<int32>(std::clamp<int64>(Display.GetView("FrameRateLimit").GetInt(0), 0, std::numeric_limits<int32>::max())));
			Settings.SetVSyncEnabled(Display.GetView("VSyncEnabled").GetBool(true));
			Settings.SetLimitBackgroundFrameRate(Display.GetView("LimitBackgroundFrameRate").GetBool(true));
			Settings.SetBackgroundFrameRateLimit(static_cast<int32>(std::clamp<int64>(
				Display.GetView("BackgroundFrameRateLimit").GetInt(30), 1, std::numeric_limits<int32>::max())));
		}
	}

	auto ApplyAppearanceSettings(const FMainFrameSettings& Settings) -> void
	{
		const float Scale = Settings.GetUIScale();
		FEditorStyle::Get().Publish(FEditorTheme::ForPreferences(Settings.GetColorTheme() == MonaImGui::EColorTheme::Light, Scale));
		MonaImGui::SetColorTheme(Settings.GetColorTheme());
		MonaImGui::SetGlobalUIScale(Scale);
	}

	auto ApplyDisplaySettings(const FMainFrameSettings& Settings, DEngine* Engine) -> void
	{
		if (Engine)
		{
			Engine->SetFrameRateLimit(Settings.GetFrameRateLimit());
			Engine->SetBackgroundFrameRateLimit(Settings.GetEffectiveBackgroundFrameRateLimit());
		}
		if (auto* Renderer = Mona::FMonaApplication::Get().GetRenderer())
			Renderer->SetPresentationPolicyOverride(Settings.IsVSyncEnabled()
				? EViewportPresentationPolicy::FramePaced : EViewportPresentationPolicy::Unsynchronized);
	}

	auto FMainFrameSettings::Load() -> bool
	{
		const std::vector<FMonitorInfo> Monitors = EnumerateMonitors();
		if (!Monitors.empty())
		{
			WindowWidth = std::min(1600, static_cast<int32>(Monitors.front().WorkSize.x * 0.9f));
			WindowHeight = std::min(1000, static_cast<int32>(Monitors.front().WorkSize.y * 0.9f));
			UIScale = Monitors.front().WorkSize.y >= 1800 ? 1.5f : Monitors.front().WorkSize.y >= 1300 ? 1.25f : 1.0f;
		}

		const std::string HostPath = FPaths::LaunchConfigsDir() + MainFrameSettingsFileName;
		if (!std::filesystem::exists(HostPath)) return true;

		FYamlDocument Document;
		if (const auto Loaded = Document.LoadFromFile(HostPath); !Loaded)
		{
			DURIN_WARN("Failed to load editor host settings: {}", Loaded.error().ToString());
			return false;
		}
		LoadDisplaySettings(Document.GetRootView().GetView("Display"), *this);
		return true;
	}

	auto FMainFrameSettings::Save() const -> bool
	{
		FYamlDocument Document;
		FYamlNodeRef Display = Document.GetMutableRoot().AddMap("Display");
		Display.SetChildValue("WindowWidth", WindowWidth);
		Display.SetChildValue("WindowHeight", WindowHeight);
		Display.SetChildValue("UIScale", static_cast<double>(UIScale));
		Display.SetChildValue("ColorTheme", ColorTheme == MonaImGui::EColorTheme::Light ? "Light" : "Dark");
		Display.SetChildValue("WindowMaximized", bWindowMaximized);
		Display.SetChildValue("VSyncEnabled", bVSyncEnabled);
		Display.SetChildValue("FrameRateLimit", FrameRateLimit);
		Display.SetChildValue("LimitBackgroundFrameRate", bLimitBackgroundFrameRate);
		Display.SetChildValue("BackgroundFrameRateLimit", BackgroundFrameRateLimit);
		if (!Document.SaveToFile(FPaths::LaunchConfigsDir() + MainFrameSettingsFileName))
		{
			DURIN_WARN("Failed to save editor host settings.");
			return false;
		}
		return true;
	}

	auto FMainFrameSettings::SetDisplaySettings(int32 Width, int32 Height, float Scale) -> void
	{
		WindowWidth = Width;
		WindowHeight = Height;
		UIScale = std::clamp(Scale, 0.75f, 2.0f);
	}
}
