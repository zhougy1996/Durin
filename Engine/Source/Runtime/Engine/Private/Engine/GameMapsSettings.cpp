#include "Engine/GameMapsSettings.h"

#include "Engine/Level.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/World.h"
#include "Engine/RuntimeProjectConfig.h"
#include "Project/Project.h"

namespace Durin
{
	auto DGameMapsSettings::IsInProjectMount(std::string_view MountRoot, const FPackagePath& Path) -> bool
	{
		if (MountRoot.empty()) return false;
		const auto Text = Path.GetView();
		return Text.starts_with(MountRoot) && (MountRoot.ends_with('/')
			|| (Text.size() > MountRoot.size() && Text[MountRoot.size()] == '/'));
	}

	namespace
	{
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
		const auto Maps = ReadGameMapsSettings(Project);
		if (!Maps) { OutError = Maps.error(); return false; }
		const auto& Package = Maps->EditorStartupMap;
		if (!Package) { OutError = Package.error(); return false; }
		if (!Package->IsValid()) return true;
		if (const auto Result = ResolveLevelPackage(*Package, OutPath); !Result)
		{
			OutError = std::format("Editor startup map '{}' is invalid: {}", Package->GetView(), Result.error());
			return false;
		}
		if (!IsInProjectMount(Project.MountRoot, OutPath.GetPackagePath()))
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
		const auto Maps = ReadGameMapsSettings(Project);
		if (!Maps) { OutError = Maps.error(); return false; }
		const auto& Package = Maps->GameDefaultMap;
		if (!Package) { OutError = Package.error(); return false; }
		if (Package->IsValid())
		{
			if (const auto Resolved = ResolveLevelPackage(*Package, OutPath); !Resolved)
				OutPath = FSoftObjectPath(*Package);
		}
		return true;
	}

	auto DGameMapsSettings::SaveMaps(const FProjectInfo& Project, const std::optional<FSoftObjectPath>& StartupMap,
		const std::optional<FSoftObjectPath>& DefaultMap, std::string& OutError) -> bool
	{
		OutError.clear();
		if (!StartupMap && !DefaultMap) return true;
		if (StartupMap && StartupMap->IsValid() && !IsInProjectMount(Project.MountRoot, StartupMap->GetPackagePath()))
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
