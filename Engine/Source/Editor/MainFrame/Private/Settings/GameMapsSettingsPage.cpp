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
			.Description = "Choose the levels to load when the editor and game start.",
			.bProject = true,
			.Describe = [this](ISettingsForm& Form) { Describe(Form); },
			.OnOpen = [this] { Reload(); },
			.CanEdit = [this] { return CanEdit(); },
			.Draft = FSettingsDraft{
				.HasChanges = [this] { return HasChanges(); },
				.Apply = [this](std::string& Error) { return Apply(Error); }},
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

	auto FGameMapsSettingsPage::HasChanges() const -> bool
	{
		return Draft && (Draft->EditorStartupMap.ToSoftObjectPath() != SavedStartupMap
			|| Draft->GameDefaultMap.ToSoftObjectPath() != SavedDefaultMap);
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
		if (!LoadError.empty()) Form.Note(LoadError);
		auto Map = [&](std::string Label, auto Member, const FSoftObjectPath& Saved, std::string Mount) {
			const auto Value = (Draft.Get()->*Member).ToSoftObjectPath();
			if (Value != Saved) Label += "  ·  Modified";
			Form.Section(std::move(Label));
			Form.Asset("", DWorld::StaticClass(), std::move(Mount), Value,
				[this, Member](const FSoftObjectPath& Path) {
					if (!CanEdit()) return false;
					Draft.Get()->*Member = Path;
					return true;
				});
		};
		Map("Editor startup map", &DGameMapsSettings::EditorStartupMap, SavedStartupMap, Project->MountRoot);
		Form.Note("Choose a level from " + Project->MountRoot + " to open with this project.");
		Map("Game default map", &DGameMapsSettings::GameDefaultMap, SavedDefaultMap, {});
		Form.Note("The game loads this level when no map is specified.");
		Form.Action("Revert", HasChanges() || !LoadError.empty(), [this](std::string&) { Reload(); return true; });
	}

	auto FGameMapsSettingsPage::Apply(std::string& Error) -> bool
	{
		if (!CanEdit())
		{
			Error = "Stop Play and check that the same project is still open before applying maps.";
			return false;
		}
		const auto Startup = Draft->EditorStartupMap.ToSoftObjectPath();
		const auto Default = Draft->GameDefaultMap.ToSoftObjectPath();
		if (!DGameMapsSettings::SaveMaps(*GetCurrentProject(),
			Startup != SavedStartupMap ? std::optional(Startup) : std::nullopt,
			Default != SavedDefaultMap ? std::optional(Default) : std::nullopt, Error)) return false;
		Reload(false);
		return true;
	}
}
