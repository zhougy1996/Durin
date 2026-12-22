#include "Settings/GameMapsSettingsPage.h"

#include "Asset/AssetPicker.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "Editor/EditorEngine.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/World.h"
#include "MonaImGui.h"
#include "Project/Project.h"
#include "Engine/ProjectConfig.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto DrawMapPicker(const char* Label, TSoftObjectPtr<DWorld>& Map, std::span<char> Search,
			std::string_view Mount, std::string& OutError) -> void
		{
			ImGui::PushID(Label);
			ImGui::TextUnformatted(Label);
			ImGui::SetNextItemWidth(-1.0f);
			const auto Selection = Map.ToSoftObjectPath().ToString();
			const auto Result = AssetPicker::Draw({
				.SearchHint = "Search maps...",
				.RequiredClass = DWorld::StaticClass(),
				.ClassPolicy = EAssetClassPolicy::Exact,
				.AssignmentMode = EAssetAssignmentMode::AssetPath,
				.CurrentSelectionPath = Selection,
				.SearchText = Search,
				.AssignPathSelection = [&](std::string_view Selected, std::string& Error) {
					FSoftObjectPath Path;
					if (!Selected.empty() && (!FSoftObjectPath::TryCreate(Selected, Path) || !Path.IsTopLevelAsset()))
					{
						Error = "Select the top-level World asset for this map package.";
						return false;
					}
					Map = std::move(Path);
					return true;
				},
				.PathPrefixFilter = Mount,
			});
			ImGui::PopID();
			if (!Result.Error.empty()) OutError = Result.Error;
		}
	}

	FGameMapsSettingsPage::FGameMapsSettingsPage(DEditorEngine& InEditor)
		: Editor(&InEditor)
		, Registration({
			.Id = PageId,
			.Label = "Maps",
			.Keywords = "project settings level startup game default",
			.Description = "Choose the maps opened at editor and game startup.",
			.bProject = true,
			.Draw = [this](std::string& Error) { Draw(Error); },
			.OnOpen = [this] { Reload(); },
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

	auto FGameMapsSettingsPage::Draw(std::string& OutError) -> void
	{
		const auto* Project = GetCurrentProject();
		if (!Project)
		{
			ImGui::TextDisabled("No project is currently open.");
			return;
		}
		if (!Draft || ProjectFile != Project->ProjectFile) Reload();
		ImGui::TextUnformatted(Project->Name.c_str());
		ImGui::TextWrapped("%s", Project->ProjectFile.c_str());
		const auto* Host = Editor.Get();
		const bool bCanEdit = Host && !Host->IsPlaying();
		if (!bCanEdit) ImGui::TextDisabled("Stop Play before changing project settings.");
		if (!LoadError.empty()) ImGui::TextWrapped("%s", LoadError.c_str());
		ImGui::BeginDisabled(!bCanEdit);
		DrawMapPicker("Editor startup map", Draft->EditorStartupMap, StartupSearch, Project->MountRoot, OutError);
		DrawMapPicker("Game default map", Draft->GameDefaultMap, DefaultSearch, {}, OutError);
		const auto StartupMap = Draft->EditorStartupMap.ToSoftObjectPath();
		const auto DefaultMap = Draft->GameDefaultMap.ToSoftObjectPath();
		const bool bStartupChanged = StartupMap != SavedStartupMap;
		const bool bDefaultChanged = DefaultMap != SavedDefaultMap;

		if (ImGui::Button("Revert"))
		{
			Reload();
			OutError.clear();
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(!bStartupChanged && !bDefaultChanged);
		if (ImGui::Button("Apply") && DGameMapsSettings::SaveMaps(*Project,
			bStartupChanged ? std::optional(StartupMap) : std::nullopt,
			bDefaultChanged ? std::optional(DefaultMap) : std::nullopt, OutError))
			Reload(false);
		ImGui::EndDisabled();
		ImGui::EndDisabled();
	}
}
