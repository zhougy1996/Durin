#include "Assets/SceneImportDialog.h"

#include "Import/AssetDestinationValidation.h"
#include "Dialogs/FileDialog.h"
#include "Project/Project.h"
#include "Misc/StringConvert.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "Feedback/SlowTaskWidget.h"
#include "AssetForge/Builtins/ImportFeedback.h"

namespace Durin::LevelEditor
{
	FSceneImportDialog::FSceneImportDialog(FImportDialogCallbacks InCallbacks)
		: Callbacks(std::move(InCallbacks)) {}

	auto FSceneImportDialog::Open(std::string_view InDestinationDirectory) -> void
	{
		if (!Import.TryOpen()) return;
		bCloseWhenFinished = false;
		SourcePathBuffer.fill(0);
		Coordinates.Reset();
		DestinationDirectory.Reset(InDestinationDirectory);
		ModalState.RequestOpen();
	}

	auto FSceneImportDialog::Draw(bool bAllowAssetMutation) -> void
	{
		auto* Status = Import.Tick();
		ModalState.OpenPopupIfRequested("Import Scene Source");
		const MonaImGui::FUIStyleMetrics Metrics = MonaImGui::GetUIStyleMetrics();
		ImGui::SetNextWindowSize(ImVec2(Metrics.WidePopupWidth, 0.0f), ImGuiCond_Appearing);
		if (!ImGui::BeginPopupModal("Import Scene Source", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize
				| ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) return;
		const bool bCompleted = Status && Status->GetProgress().Phase == EAssetImportPhase::Completed;
		if (std::exchange(Import.bCompletionPending, false))
		{
			const auto& Result = Status->GetReport();
			if (!Result.ImportedPackages.empty()) Callbacks.NotifyImportedDirectory(DestinationDirectory.GetPath());
			if (!Result && (!bCloseWhenFinished || !Result.ImportedPackages.empty()))
				Callbacks.Report(Result.ImportedPackages.empty() ? Result.Message
					: std::format("{} package(s) imported before import stopped. {}", Result.ImportedPackages.size(), Result.Message));
			if (Result || bCloseWhenFinished)
			{
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
				return;
			}

		}
		if (Status && !bCompleted && Status->GetProgress().Phase != EAssetImportPhase::Ready)
		{
			const auto Progress = AssetForge::Builtins::MakeAssetImportFeedback(Status->GetProgress(), SourcePathBuffer.data());
			if (DrawSlowTaskProgress(Progress, true, false))
			{
				Status->Cancel();
				bCloseWhenFinished = true;
			}
			if (Import.Execution && ImGui::Button("Continue in background"))
			{
				Import.ResetSession();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
			return;
		}

		ImGui::TextUnformatted("Import the assets described by an FBX Scene source.");
		ImGui::TextWrapped("One-time import. Reimport is unavailable; use a new destination for later imports.");
		ImGui::TextDisabled("Outputs are peer assets grouped by type inside one destination directory.");
		ImGui::Spacing();
		ImGui::SeparatorText("Source model");
		ImGui::TextDisabled("The selected source and its relative dependencies remain in place.");
		const float BrowseButtonWidth = Metrics.StandardButtonWidth;
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x
			- BrowseButtonWidth - ImGui::GetStyle().ItemSpacing.x);
		ImGui::InputTextWithHint("##SceneImportSource",
			"Choose an FBX Scene source...", SourcePathBuffer.data(),
			SourcePathBuffer.size(), ImGuiInputTextFlags_ReadOnly);
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(BrowseButtonWidth, 0.0f))) BrowseSource();

		const std::filesystem::path SourcePath(SourcePathBuffer.data());
		const bool bHasSource = SourcePathBuffer[0] != '\0';
		const std::string Extension = StringUtils::FoldAscii(
			SourcePath.extension().generic_string());
		const bool bSupportedSource = Extension == ".fbx";
		if (bHasSource) ImGui::TextDisabled("%s", SourcePath.filename().generic_string().c_str());

		ImGui::Spacing();
		ImGui::SeparatorText("Coordinate system");
		ImGui::BeginGroup();
		Coordinates.Draw();
		ImGui::EndGroup();
		if (ImGui::IsItemEdited()) Import.ResetSession();
		ImGui::Spacing();
		ImGui::SeparatorText("Destination");
		const std::string PreviousDirectory(DestinationDirectory.GetPath());
		if (DestinationDirectory.DrawRow("Output directory", "##SceneImportDirectory",
			"/Project/Imported/SceneName", "Choose...", BrowseButtonWidth))
			BrowseDestinationDirectory();
		if (PreviousDirectory != DestinationDirectory.GetPath()) Import.bPreviewDirty = true;
		const FContentDirectoryValidation DestinationValidation = DestinationDirectory.Inspect();
		std::optional<std::string> ImportSettingsError;
		const bool bImportSettingsValid = Coordinates.IsSettingsAreValid(ImportSettingsError);
		if (!Import.Session && !Import.Execution && bSupportedSource && bImportSettingsValid && DestinationValidation)
		{
			Import.Session = std::make_unique<AssetForge::Builtins::FSceneImportPreview>(
				SourcePathBuffer.data(), DestinationValidation.DirectoryPath, Coordinates.GetSettings(),
				AssetForge::Builtins::FAssetImportOptions{.MeshMode = AssetForge::Builtins::EAssetImportMeshMode::Combined});
		}
		Import.DrawMaterials(DestinationValidation.DirectoryPath,
			bAllowAssetMutation && DestinationValidation && bSupportedSource && bImportSettingsValid,
			/*bAllowExisting=*/false, Callbacks);
		if ((Import.Execution || (Import.Session && Import.Session->GetProgress().Phase == EAssetImportPhase::Completed)) && ImGui::Button("Retry preparation"))
			Import.ResetSession();
		if (DestinationValidation.bDirectoryPathValid
			&& DestinationValidation.bMountedDestination && bSupportedSource)
		{
			ImGui::BeginChild("SceneImportOutputPreview",
				ImVec2(0.0f, MonaImGui::ScaleUI(112.0f)), ImGuiChildFlags_Borders);
			ImGui::TextDisabled("Source filename");
			ImGui::TextUnformatted(SourcePath.generic_string().c_str());
			ImGui::TextDisabled("Output directory");
			ImGui::TextUnformatted(DestinationValidation.DirectoryPath.ToString().c_str());
			for (const auto& Output : Import.OutputPreview.Outputs)
				ImGui::TextWrapped("%s: %s", Output.Role.c_str(), Output.AssetPath.ToString().c_str());
			ImGui::EndChild();
		}

		std::string ValidationMessage;
		if (!bHasSource) ValidationMessage = "Select a source model to continue.";
		else if (!bSupportedSource) ValidationMessage = "Scene import supports FBX files. Use glTF / GLB Assets for glTF sources.";
		else if (!bImportSettingsValid) ValidationMessage = *ImportSettingsError;
		else if (!DestinationValidation) ValidationMessage = FormatContentDirectoryValidation(DestinationValidation);
		else if (!Import.Session || Import.Session->GetProgress().Phase != EAssetImportPhase::Ready) ValidationMessage = "Scene preparation is not ready.";
		else if (Import.bPreviewDirty) ValidationMessage = "Validating import outputs...";
		else if (!Import.OutputPreview.bSucceeded) ValidationMessage = Import.OutputPreview.Message;
		DrawImportDialogWarning(ValidationMessage);
		ImGui::TextWrapped("Model imports create new assets. Choose an unoccupied output directory.");

		ImGui::Spacing();
		ImGui::Separator();
		if (!bAllowAssetMutation) DrawImportDialogWarning("Asset imports are unavailable during Play.");
		ImGui::BeginDisabled(!bAllowAssetMutation || !Import.OutputPreview.bSucceeded || !ValidationMessage.empty());
		if (ImGui::Button("Import Scene", ImVec2(MonaImGui::ScaleUI(150.0f), 0.0f)))
			Import.Submit(DestinationValidation.DirectoryPath, Callbacks);
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (MonaImGui::DialogButton("Cancel", true))
		{
			if (Import.Session) Import.Session->Cancel();
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	auto FSceneImportDialog::BrowseSource() -> void
	{
		FFileDialogRequest Request;
		Request.ParentWindowHandle = ImGui::GetMainViewport()->PlatformHandleRaw;
		Request.Title = "Select an FBX Scene Source";
		Request.Filters = {{"Autodesk FBX", "*.fbx"}, {"All Files", "*.*"}};
		if (const FProjectInfo* Project = GetCurrentProject())
			Request.InitialDirectory = Project->ProjectDir;
		if (SourcePathBuffer[0] != '\0')
			Request.InitialDirectory = std::filesystem::path(
				SourcePathBuffer.data()).parent_path().generic_string();
		const FFileDialogResult Result = OpenFileDialog(Request);
		if (Result.Status == EFileDialogStatus::Cancelled) return;
		if (Result.Status == EFileDialogStatus::Error) { Callbacks.Report(Result.ErrorMessage); return; }
		if (Result.FilePath.size() >= SourcePathBuffer.size())
		{
			Callbacks.Report("The selected file path is too long for the import form.");
			return;
		}
		SourcePathBuffer.fill(0);
		Import.ResetSession();
		bCloseWhenFinished = false;
		std::memcpy(SourcePathBuffer.data(), Result.FilePath.data(),
			std::min(Result.FilePath.size(), SourcePathBuffer.size() - 1));
		Coordinates.Reset();
		Import.MaterialOptions.Overrides.clear();
		Import.OutputPreview = {};
		const std::string SceneName = StringUtils::SanitizeFileName(
			std::filesystem::path(Result.FilePath).stem().generic_string(), "Scene");
		const FProjectInfo* Project = GetCurrentProject();
		DestinationDirectory.SuggestPath(DestinationDirectory.MakeSuggestedPath(
			SceneName, (Project ? Project->MountRoot : "/") + std::string("Imported/")));
	}

	auto FSceneImportDialog::BrowseDestinationDirectory() -> void
	{
		(void)DestinationDirectory.Browse("Choose a Scene Output Directory",
			"The selected directory path is too long for the import form.",
			"Scene outputs must be saved inside a package-enabled mount.", Callbacks);
		Import.bPreviewDirty = true;
	}
} // namespace Durin::LevelEditor
