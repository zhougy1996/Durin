#include "Settings/GameMapsSettingsPage.h"

#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "Editor/EditorEngine.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/World.h"
#include "Project/Project.h"
#include "Engine/ProjectConfig.h"

namespace Durin::MainFrame
{
	FGameMapsSettingsPage::FGameMapsSettingsPage(DEditorEngine& InEditor)
		: Editor(&InEditor)
		, Registration({
			.Id = PageId,
			.Label = "Maps",
			.Keywords = "project settings level startup game default",
			.Description = "Select a map path to change it.",
			.bProject = true,
			.Describe = [this](ISettingsForm& Form) { Describe(Form); },
			.OnOpen = [this] { Reload(); },
			.CanEdit = [this] { return CanEdit(); },
		})
	{}

	auto FGameMapsSettingsPage::Reload(bool bReadDisk) -> void
	{
		if (!Draft) Draft.Reset(NewObject<DGameMapsSettings>(GetTransientPackage()));
		SavedStartupMap = {};
		SavedDefaultMap = {};
		LoadError.clear();
		const auto* Project = GetCurrentProject();
		ProjectFile = Project ? Project->ProjectFile : std::string{};
		if (Project && (!bReadDisk || ReloadProjectConfig(LoadError)))
		{
			std::string GameError;
			DGameMapsSettings::LoadEditorStartupMap(*Project, SavedStartupMap, LoadError);
			DGameMapsSettings::LoadGameDefaultMap(*Project, SavedDefaultMap, GameError);
			if (!GameError.empty())
			{
				if (!LoadError.empty()) LoadError += "\n";
				LoadError += GameError;
			}
		}
		Draft->EditorStartupMap = SavedStartupMap;
		Draft->GameDefaultMap = SavedDefaultMap;
	}

	auto FGameMapsSettingsPage::CanEdit() const -> bool
	{
		const auto* Host = Editor.Get();
		const auto* Project = GetCurrentProject();
		return Host && !Host->IsPlaying() && Project && ProjectFile == Project->ProjectFile;
	}

	auto FGameMapsSettingsPage::Describe(ISettingsForm& Form) -> void
	{
		const auto* Project = GetCurrentProject();
		if (!Project) return Form.Note("No project is currently open.");
		Form.Note("Project  ·  " + Project->Name, Project->ProjectFile);
		if (!LoadError.empty()) Form.Note(LoadError);
		if (!CanEdit()) return Form.Note("Stop Play before changing project settings.");
		auto Map = [&](const char* Label, auto Member, std::string Mount) {
			Form.Asset(Label, DWorld::StaticClass(), std::move(Mount), (Draft.Get()->*Member).ToSoftObjectPath(),
				[this, Member](const FSoftObjectPath& Path) {
					if (!CanEdit()) return false;
					Draft.Get()->*Member = Path;
					return true;
				});
		};
		Map("Editor startup map", &DGameMapsSettings::EditorStartupMap, Project->MountRoot);
		Map("Game default map", &DGameMapsSettings::GameDefaultMap, {});
		Form.Action("Revert", true, [this](std::string&) { Reload(); return true; });
		Form.Action("Apply", Draft->EditorStartupMap.ToSoftObjectPath() != SavedStartupMap
			|| Draft->GameDefaultMap.ToSoftObjectPath() != SavedDefaultMap,
			[this](std::string& Error) { return Apply(Error); });
	}

	auto FGameMapsSettingsPage::Apply(std::string& Error) -> bool
	{
		if (!CanEdit()) return false;
		const auto Startup = Draft->EditorStartupMap.ToSoftObjectPath();
		const auto Default = Draft->GameDefaultMap.ToSoftObjectPath();
		if (!DGameMapsSettings::SaveMaps(*GetCurrentProject(),
			Startup != SavedStartupMap ? std::optional(Startup) : std::nullopt,
			Default != SavedDefaultMap ? std::optional(Default) : std::nullopt, Error)) return false;
		Reload(false);
		return true;
	}
}
