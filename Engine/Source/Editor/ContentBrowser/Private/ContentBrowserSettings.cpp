#include "ContentBrowser/ContentBrowserTool.h"

#include "Misc/Paths.h"
#include "Yaml/Yaml.h"

namespace Durin::ContentBrowser
{
	namespace
	{
		constexpr const char* SettingsFileName = "ContentBrowserSettings.yaml";

		auto LoadValues(const FYamlNodeView& Node) -> FPresentationSettings
		{
			FPresentationSettings Settings;
			Settings.ViewMode = static_cast<uint8>(std::clamp<int64>(
				Node.GetView("ViewMode").GetInt(0), 0, 1));
			const double IconSize = Node.GetView("IconSize").GetDouble(
				FPresentationSettings::DefaultIconSize);
			Settings.IconSize = std::isfinite(IconSize)
				? static_cast<float>(std::clamp(IconSize,
					static_cast<double>(FPresentationSettings::MinimumIconSize),
					static_cast<double>(FPresentationSettings::MaximumIconSize)))
				: FPresentationSettings::DefaultIconSize;
			Settings.bIconSizeLocked =
				Node.GetView("IconSizeLocked").GetBool(false);
			const double TreeWidth = Node.GetView("TreeWidth").GetDouble(
				FPresentationSettings::DefaultTreeRatio);
			// Legacy settings always wrote 0.24, even if the splitter had never moved.
			const auto Manual = Node.GetView("ManualTreeWidth");
			if (std::isfinite(TreeWidth) && Manual.GetBool(static_cast<float>(TreeWidth) != FPresentationSettings::DefaultTreeRatio))
			{
				const float Minimum = Manual.GetBool(false) ? 0.f : FPresentationSettings::MinimumTreeRatio;
				Settings.TreeWidth = std::clamp(static_cast<float>(TreeWidth), Minimum, FPresentationSettings::MaximumTreeRatio);
			}
			Settings.bShowHiddenFiles =
				Node.GetView("ShowHiddenFiles").GetBool(false);
			Settings.LastDirectory =
				Node.GetView("LastDirectory").GetString();
			Settings.bSaveAssetsOnPaste = Node.GetView("SaveAssetsOnPaste").GetBool(Settings.bSaveAssetsOnPaste);
			const auto Favorites = Node.GetView("FavoriteFolders");
			if (Favorites.IsSequence())
			{
				for (size_t I = 0; I < Favorites.Num(); ++I)
				{
					auto Path = Favorites.GetView(I).GetString();
					if (Path.size() < 3 || !Path.starts_with('/') || !Path.ends_with('/')
						|| Path.contains("//") || Path.contains("/../") || Path.contains("/./") || Path.contains('\\')) continue;
					if (!std::ranges::contains(Settings.FavoriteFolders, Path))
						Settings.FavoriteFolders.push_back(std::move(Path));
				}
			}
			return Settings;
		}
	}

	auto SavePresentationSettings(const FPresentationSettings& Settings) -> bool
	{
		FYamlDocument Document;
		FYamlNodeRef Root = Document.GetMutableRoot();
		Root.EnsureMap();
		Root.SetChildValue("ViewMode", static_cast<int64>(Settings.ViewMode));
		Root.SetChildValue("IconSize", static_cast<double>(Settings.IconSize));
		Root.SetChildValue("IconSizeLocked", Settings.bIconSizeLocked);
		Root.SetChildValue("ManualTreeWidth", Settings.TreeWidth.has_value());
		Root.SetChildValue("TreeWidth", static_cast<double>(Settings.TreeWidth.value_or(FPresentationSettings::DefaultTreeRatio)));
		Root.SetChildValue("ShowHiddenFiles", Settings.bShowHiddenFiles);
		Root.SetChildValue("LastDirectory", Settings.LastDirectory);
		Root.SetChildValue("SaveAssetsOnPaste", Settings.bSaveAssetsOnPaste);
		auto Favorites = Root.AddSequence("FavoriteFolders");
		for (const auto& Path : Settings.FavoriteFolders) Favorites.AppendValue(Path);
		return Document.SaveToFile(
			FPaths::LaunchConfigsDir() + SettingsFileName);
	}

	auto LoadPresentationSettings(
		FPresentationSettings& Settings, std::string* OutWarning) -> bool
	{
		Settings = {};
		const std::string SettingsPath =
			FPaths::LaunchConfigsDir() + SettingsFileName;
		if (std::filesystem::exists(SettingsPath))
		{
			FYamlDocument Document;
			if (const auto Loaded = Document.LoadFromFile(SettingsPath); !Loaded)
			{
				if (OutWarning) *OutWarning = Loaded.error().ToString();
				return false;
			}
			Settings = LoadValues(Document.GetRootView());
			return true;
		}

		if (SavePresentationSettings(Settings)) return true;
		if (OutWarning && OutWarning->empty())
			*OutWarning = "Could not save Content Browser settings.";
		return false;
	}
} // namespace Durin::ContentBrowser
