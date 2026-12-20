#include "GltfAssetImportDialog.h"

#include "Import/AssetDestinationValidation.h"
#include "Dialogs/FileDialog.h"
#include "Project/Project.h"
#include "Misc/StringConvert.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "Feedback/SlowTaskWidget.h"
#include "AssetForge/Builtins/ImportFeedback.h"

namespace Durin
{
	FGltfAssetImportDialog::FGltfAssetImportDialog(FImportDialogCallbacks InCallbacks)
		: Callbacks(std::move(InCallbacks)) {}

	auto FGltfAssetImportDialog::Open(std::string_view InDestinationDirectory) -> void
	{
		if (!Import.TryOpen()) return;
		SourcePathBuffer.fill(0);
		Coordinates.Reset();
		Coordinates.SetPreset(FMeshCoordinateImportModel::EPreset::YUpNegativeZForward);
		ImportOptions = {};
		SourceMeshes.clear();
		SourceScenes.clear();
		DestinationDirectory.Reset(InDestinationDirectory);
		ModalState.RequestOpen();
	}

	auto FGltfAssetImportDialog::Draw(bool bAllowAssetMutation) -> void
	{
		auto* Status = Import.Tick();
		ModalState.OpenPopupIfRequested("Import glTF Assets");
		const MonaImGui::FUIStyleMetrics Metrics = MonaImGui::GetUIStyleMetrics();
		ImGui::SetNextWindowSize(ImVec2(Metrics.WidePopupWidth, std::min(MonaImGui::ScaleUI(780), ImGui::GetMainViewport()->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
		if (!ImGui::BeginPopupModal("Import glTF Assets", nullptr,
			ImGuiWindowFlags_NoResize
				| ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) return;
		const bool bCompleted = Status && Status->GetProgress().Phase == EAssetImportPhase::Completed;
		if (std::exchange(Import.bCompletionPending, false))
		{
			const auto& Result = Status->GetReport();
			if (!Result.ImportedPackages.empty()) Callbacks.NotifyImportedDirectory(DestinationDirectory.GetPath());
			if (!Result)
				Callbacks.Report(Result.ImportedPackages.empty() ? Result.Message
					: std::format("{} package(s) imported before import stopped. {}", Result.ImportedPackages.size(), Result.Message));
		}
		if (bCompleted)
		{
			const auto& Result = Status->GetReport();
			ImGui::SeparatorText(Result ? "Import completed" : "Import stopped");
			ImGui::TextWrapped("%s", Result.Message.c_str());
			for (const auto& Diagnostic : Result.Diagnostics) ImGui::TextWrapped("%s", Diagnostic.Message.c_str());
			constexpr const char* States[] = {"Unexecuted", "Imported", "Preserved", "Failed"};
			for (const auto& Output : Result.Outputs)
			{
				ImGui::TextWrapped("%s: %s", States[static_cast<size_t>(Output.State)], Output.AssetPath.ToString().c_str());
				if (Output.State == EImportOutputState::Imported || Output.State == EImportOutputState::Preserved)
				{
					ImGui::PushID(Output.StableIdentity.c_str());
					if (ImGui::SmallButton("Show asset")) Callbacks.NotifyAssetCreated(Output.AssetPath.ToString());
					ImGui::PopID();
				}
			}
			if (ImGui::Button("Close")) { Import.ResetSession(); ImGui::CloseCurrentPopup(); }
			ImGui::SameLine();
			if (ImGui::Button("Prepare again")) Import.ResetSession();
			ImGui::EndPopup();
			return;
		}
		if (Status && !bCompleted && Status->GetProgress().Phase != EAssetImportPhase::Ready)
		{
			const auto Progress = AssetForge::Builtins::MakeAssetImportFeedback(Status->GetProgress(), SourcePathBuffer.data());
			if (DrawSlowTaskProgress(Progress, true, false))
			{
				Status->Cancel();
			}
			if (Import.Execution && ImGui::Button("Continue in background"))
			{
				Import.ResetSession();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
			return;
		}

		ImGui::TextUnformatted("Import meshes, materials and textures from a glTF or GLB source.");
		ImGui::TextWrapped("One-time import. Reimport is unavailable; use a new destination for later imports.");
		ImGui::TextDisabled("Outputs are peer assets grouped by type inside one destination directory.");
		ImGui::Spacing();
		ImGui::SeparatorText("Source model");
		ImGui::TextDisabled("The selected source and its relative dependencies remain in place.");
		const float BrowseButtonWidth = Metrics.StandardButtonWidth;
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x
			- BrowseButtonWidth - ImGui::GetStyle().ItemSpacing.x);
		ImGui::InputTextWithHint("##SceneImportSource",
			"Choose a glTF or GLB source...", SourcePathBuffer.data(),
			SourcePathBuffer.size(), ImGuiInputTextFlags_ReadOnly);
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(BrowseButtonWidth, 0.0f))) BrowseSource();

		const std::filesystem::path SourcePath(SourcePathBuffer.data());
		const bool bHasSource = SourcePathBuffer[0] != '\0';
		const std::string Extension = StringUtils::FoldAscii(
			SourcePath.extension().generic_string());
		const bool bSupportedSource = Extension == ".gltf" || Extension == ".glb";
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
			"/Project/Imported/ModelName", "Choose...", BrowseButtonWidth))
			BrowseDestinationDirectory();
		if (PreviousDirectory != DestinationDirectory.GetPath()) Import.bPreviewDirty = true;
		const FContentDirectoryValidation DestinationValidation = DestinationDirectory.Inspect();
		std::optional<std::string> ImportSettingsError;
		const bool bImportSettingsValid = Coordinates.IsSettingsAreValid(ImportSettingsError);
		if (!Import.Session && bSupportedSource && bImportSettingsValid && DestinationValidation)
		{
			Import.Session = std::make_unique<AssetForge::Builtins::FSceneImportPreview>(
				SourcePathBuffer.data(), DestinationValidation.DirectoryPath, Coordinates.GetSettings(), ImportOptions);
		}
		DrawOutputs();
		Import.DrawMaterials(DestinationValidation.DirectoryPath,
			bAllowAssetMutation && DestinationValidation && bSupportedSource && bImportSettingsValid,
			/*bAllowExisting=*/true, Callbacks);
		if (Import.Session && Import.Session->GetProgress().Phase == EAssetImportPhase::Completed && ImGui::Button("Retry preparation"))
			Import.ResetSession();
		if (!Import.bPreviewDirty && !Import.OutputPreview.Outputs.empty())
		{
			ImGui::SeparatorText("Planned assets");
			constexpr const char* Dispositions[] = {"Create", "Update", "Preserve", "Conflict"};
			ImGui::BeginChild("GltfOutputPreview", ImVec2(0, MonaImGui::ScaleUI(180)), ImGuiChildFlags_Borders);
			for (const auto& Output : Import.OutputPreview.Outputs)
				ImGui::TextWrapped("%s %s: %s", Dispositions[static_cast<size_t>(Output.Disposition)],
					Output.Role.c_str(), Output.AssetPath.ToString().c_str());
			for (const auto& Diagnostic : Import.OutputPreview.Diagnostics) ImGui::TextWrapped("%s", Diagnostic.Message.c_str());
			ImGui::EndChild();
		}

		std::string ValidationMessage;
		if (!bHasSource) ValidationMessage = "Select a source model to continue.";
		else if (!bSupportedSource) ValidationMessage = "This importer supports glTF and GLB files.";
		else if (!bImportSettingsValid) ValidationMessage = *ImportSettingsError;
		else if (!DestinationValidation) ValidationMessage = FormatContentDirectoryValidation(DestinationValidation);
		else if (!Import.Session || Import.Session->GetProgress().Phase != EAssetImportPhase::Ready) ValidationMessage = "Source preparation is not ready.";
		else if (Import.bPreviewDirty) ValidationMessage = "Validating output selections...";
		else if (!Import.OutputPreview.bSucceeded) ValidationMessage = Import.OutputPreview.Message;
		DrawImportDialogWarning(ValidationMessage);
		ImGui::TextWrapped("One-time import. Choose a new destination for later imports.");

		ImGui::Spacing();
		ImGui::Separator();
		if (!bAllowAssetMutation) DrawImportDialogWarning("Asset imports are unavailable during Play.");
		ImGui::BeginDisabled(!bAllowAssetMutation || !Import.OutputPreview.bSucceeded || !ValidationMessage.empty());
		if (ImGui::Button("Import glTF Assets", ImVec2(MonaImGui::ScaleUI(150.0f), 0.0f)))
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

	auto FGltfAssetImportDialog::BrowseSource() -> void
	{
		FFileDialogRequest Request;
		Request.ParentWindowHandle = ImGui::GetMainViewport()->PlatformHandleRaw;
		Request.Title = "Select a glTF or GLB source";
		Request.Filters = {{"glTF and GLB", "*.gltf;*.glb"}, {"All Files", "*.*"}};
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
		std::memcpy(SourcePathBuffer.data(), Result.FilePath.data(),
			std::min(Result.FilePath.size(), SourcePathBuffer.size() - 1));
		Coordinates.Reset();
		Coordinates.SetPreset(FMeshCoordinateImportModel::EPreset::YUpNegativeZForward);
		Import.MaterialOptions.Overrides.clear();
		ImportOptions.SelectedMeshes.clear();
		ImportOptions.SelectedScenes.clear();
		Import.OutputPreview = {};
		const std::string SceneName = StringUtils::SanitizeFileName(
			std::filesystem::path(Result.FilePath).stem().generic_string(), "Scene");
		const FProjectInfo* Project = GetCurrentProject();
		DestinationDirectory.SuggestPath(DestinationDirectory.MakeSuggestedPath(
			SceneName, (Project ? Project->MountRoot : "/") + std::string("Imported/")));
	}

	auto FGltfAssetImportDialog::BrowseDestinationDirectory() -> void
	{
		(void)DestinationDirectory.Browse("Choose an Asset Output Directory",
			"The selected directory path is too long for the import form.",
			"Asset outputs must be saved inside a package-enabled mount.", Callbacks);
		Import.bPreviewDirty = true;
	}

	auto FGltfAssetImportDialog::DrawOutputs() -> void
	{
		using namespace AssetForge::Builtins;
		if (!Import.Session || Import.Session->GetProgress().Phase != EAssetImportPhase::Ready) return;
		if (SourceMeshes.empty() || Import.bPreviewDirty)
		{
			SourceMeshes = Import.Session->GetSourceMeshes();
			SourceScenes = Import.Session->GetSourceScenes();
		}
		ImGui::SeparatorText("Outputs");
		bool bChanged = false;
		int Mode = static_cast<int>(ImportOptions.MeshMode);
		if (ImGui::Combo("Mesh layout", &Mode, "One asset per source mesh\0Combine scene instances\0"))
		{
			ImportOptions.MeshMode = static_cast<EAssetImportMeshMode>(Mode);
			bChanged = true;
		}
		bChanged |= ImGui::Checkbox("Create mesh assets", &ImportOptions.bCreateMeshes);
		bChanged |= ImGui::Checkbox("Create or map materials", &ImportOptions.bCreateMaterials);
		bChanged |= ImGui::Checkbox("Create texture assets", &ImportOptions.bCreateTextures);
		if (ImGui::Checkbox("Include unused resources", &ImportOptions.bIncludeUnusedResources))
		{
			ImportOptions.SelectedMeshes.clear();
			bChanged = true;
		}
		if (!SourceScenes.empty())
		{
			uint32 Selected = ImportOptions.SelectedScenes.empty()
				? std::ranges::find(SourceScenes, true, &FAssetImportSourceScene::bDefault)->Index
				: ImportOptions.SelectedScenes.front();
			const auto Label = SourceScenes[Selected].Name.empty() ? std::format("Scene {}", Selected) : SourceScenes[Selected].Name;
			if (ImGui::BeginCombo("Source scene", Label.c_str()))
			{
				for (const auto& Scene : SourceScenes)
					if (ImGui::Selectable((Scene.Name.empty() ? std::format("Scene {}", Scene.Index) : Scene.Name).c_str(), Scene.Index == Selected))
					{
						ImportOptions.SelectedScenes = {Scene.Index};
						ImportOptions.SelectedMeshes.clear();
						bChanged = true;
					}
				ImGui::EndCombo();
			}
		}
		if (ImGui::TreeNodeEx("Source mesh resources", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::BeginChild("GltfMeshResources", ImVec2(0, MonaImGui::ScaleUI(140)), ImGuiChildFlags_Borders);
			for (auto& Mesh : SourceMeshes)
			{
				ImGui::PushID(static_cast<int>(Mesh.Index));
				const auto Name = Mesh.Name.empty() ? std::format("Mesh {}", Mesh.Index) : Mesh.Name;
				if (ImGui::Checkbox(Name.c_str(), &Mesh.bSelected))
				{
					std::vector<uint32> Selection;
					for (const auto& Row : SourceMeshes) if (Row.bSelected) Selection.push_back(Row.Index);
					if (Selection.empty()) Mesh.bSelected = true;
					else { ImportOptions.SelectedMeshes = std::move(Selection); bChanged = true; }
				}
				ImGui::SameLine(); ImGui::TextDisabled("%u primitive(s)", Mesh.PrimitiveCount);
				ImGui::PopID();
			}
			ImGui::EndChild();
			ImGui::TreePop();
		}
		if (!ImportOptions.bCreateMaterials) ImGui::TextWrapped("Mesh material slots will use the unassigned default fallback.");
		if (!ImportOptions.bCreateTextures) ImGui::TextWrapped("Materials will retain source factors with untextured fallbacks.");
		if (bChanged)
		{
			Import.MaterialOptions.Overrides.clear();
			Import.bPreviewDirty = true;
			(void)Import.Session->SetOptions(ImportOptions);
		}
	}
} // namespace Durin
