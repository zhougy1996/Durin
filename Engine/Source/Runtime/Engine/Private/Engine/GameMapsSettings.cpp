#include "Engine/GameMapsSettings.h"

#include "Engine/Level.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/World.h"
#include "Plugins/PluginResources.h"
#include "Project/Project.h"
#include "Yaml/Yaml.h"

namespace Durin
{
	namespace
	{
		auto IsInProjectMount(const FProjectInfo& Project, const FPackagePath& Path) -> bool
		{
			if (Project.MountRoot.empty()) return false;
			std::string MountRoot = Project.MountRoot;
			if (!MountRoot.ends_with('/')) MountRoot += '/';
			return Path.GetView().starts_with(MountRoot);
		}

		auto ValidateMapSelection(const FSoftObjectPath& Path, std::string& OutError) -> bool
		{
			if (!Path.IsValid()) return true;
			FSoftObjectPath Resolved;
			if (const auto Result = ResolveLevelPackage(Path.GetPackagePath(), Resolved); !Result)
			{
				OutError = Result.error().ToString();
				return false;
			}
			if (Resolved == Path) return true;
			OutError = "Select the top-level World asset for this map package.";
			return false;
		}
	}

	auto DGameMapsSettings::LoadEditorStartupMap(const FProjectInfo& Project, FSoftObjectPath& OutPath, std::string& OutError) -> bool
	{
		OutPath = {};
		OutError.clear();
		FYamlDocument Document;
		const auto Store = FProjectGameSettingsStore::ForProject(Project);
		if (!LoadProjectConfig(Store.GetSettingsFile(), Document, OutError)) return false;
		const auto Editor = Document.GetRootView().GetView("Editor");
		if (Editor.IsValid() && !Editor.IsMap())
		{
			OutError = "Configs/Project.yaml:Editor must be a YAML map.";
			return false;
		}
		const auto Value = Editor.GetView("StartupMap");
		if (!Value.IsValid()) return true;
		std::string StartupMap;
		if (!Value.GetValue(StartupMap))
		{
			OutError = "Configs/Project.yaml:Editor.StartupMap must be a YAML scalar.";
			return false;
		}
		if (StartupMap.empty()) return true;
		FPackagePath PackagePath;
		if (const auto Result = FPackagePath::TryCreateWithDiagnostic(StartupMap, PackagePath); !Result)
		{
			OutError = std::format("Editor startup map '{}' is invalid: {}", StartupMap, ToString(Result.error()));
			return false;
		}
		if (const auto Result = ResolveLevelPackage(PackagePath, OutPath); !Result)
		{
			OutError = std::format("Editor startup map '{}' is invalid: {}", StartupMap, Result.error());
			return false;
		}
		if (!IsInProjectMount(Project, OutPath.GetPackagePath()))
		{
			OutPath = {};
			OutError = "The editor startup map is outside the selected project mount.";
			return false;
		}
		return true;
	}

	auto DGameMapsSettings::ParseGameDefaultMap(const FProjectGameSettings& Game, FPackagePath& OutPath)
		-> std::expected<void, FObjectPathError>
	{
		OutPath = {};
		if (Game.DefaultLevel.empty()) return {};
		return FPackagePath::TryCreateWithDiagnostic(Game.DefaultLevel, OutPath);
	}

	auto DGameMapsSettings::LoadGameDefaultMap(const FProjectInfo& Project, FSoftObjectPath& OutPath, std::string& OutError) -> bool
	{
		OutPath = {};
		OutError.clear();
		FProjectGameSettings Game;
		if (const auto Loaded = FProjectGameSettingsStore::ForProject(Project).Load(Game); !Loaded)
		{
			OutError = Loaded.Message;
			return false;
		}
		FPackagePath Package;
		if (const auto Parsed = ParseGameDefaultMap(Game, Package); !Parsed)
		{
			OutError = std::format("Invalid Game.DefaultLevel '{}': {}", Game.DefaultLevel, ToString(Parsed.error()));
			return false;
		}
		if (Package.IsValid())
		{
			if (const auto Resolved = ResolveLevelPackage(Package, OutPath); !Resolved)
				OutPath = FSoftObjectPath(Package);
		}
		return true;
	}

	auto DGameMapsSettings::SaveMaps(const FProjectInfo& Project, const std::optional<FSoftObjectPath>& StartupMap,
		const std::optional<FSoftObjectPath>& DefaultMap, std::string& OutError) -> bool
	{
		OutError.clear();
		if (!StartupMap && !DefaultMap) return true;
		if (StartupMap && StartupMap->IsValid() && !IsInProjectMount(Project, StartupMap->GetPackagePath()))
		{
			OutError = "The editor startup map is outside the selected project mount.";
			return false;
		}
		if (StartupMap && !ValidateMapSelection(*StartupMap, OutError)) return false;
		if (DefaultMap && !ValidateMapSelection(*DefaultMap, OutError)) return false;
		const auto AuthoredPackage = [](const std::optional<FSoftObjectPath>& Map) -> std::optional<std::string_view> {
			if (!Map) return std::nullopt;
			return Map->GetPackagePath().GetView();
		};
		const auto Store = FProjectGameSettingsStore::ForProject(Project);
		if (const auto Saved = Store.SaveMapUpdate(AuthoredPackage(DefaultMap), AuthoredPackage(StartupMap)); !Saved)
		{
			OutError = Saved.Message;
			return false;
		}
		return true;
	}
}
