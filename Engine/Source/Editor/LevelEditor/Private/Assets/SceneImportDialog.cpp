#include "Assets/SceneImportDialog.h"
#include "Engine/Level.h"
#include "Workspace/LevelEditorCommands.h"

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
		bIntoLevel = false;
		bBistroSurface = false;
		Geometry = {.Pivot = AssetForge::Builtins::ESceneMeshPivot::BoundsBottomCenter, .bBakeUniformScale = true};
		Instances.clear();
		bCloseWhenFinished = false;
		SourcePathBuffer.fill(0);
		Coordinates.Reset();
		DestinationDirectory.Reset(InDestinationDirectory);
		ModalState.RequestOpen();
	}

	auto FSceneImportDialog::Draw(FLevelEditorContext& Context, bool bAllowAssetMutation) -> void
	{
		auto* Status = Import.Tick();
		ModalState.OpenPopupIfRequested("Import Scene Source");
		const MonaImGui::FUIStyleMetrics Metrics = MonaImGui::GetUIStyleMetrics();
		ImGui::SetNextWindowSize(ImVec2(Metrics.WidePopupWidth, 0.0f), ImGuiCond_Appearing);
		if (!ImGui::BeginPopupModal("Import Scene Source", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize
				| ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) return;
		const bool bCompleted = Status && Status->IsDone();
		if (std::exchange(Import.bCompletionPending, false))
		{
			const auto& Result = Status->GetReport();
			if (Import.Execution && bIntoLevel && Result && !Status->IsCanceled())
				FLevelEditorCommands::PlaceSceneInstances(Context, TargetLevel, Instances, Result);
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
			const auto Progress = AssetForge::Builtins::MakeAssetImportFeedback(*Status, SourcePathBuffer.data());
			if (DrawSlowTaskProgress(Progress, true, false))
			{
				Status->Cancel();
				bCloseWhenFinished = true;
			}
			if (Import.Execution && !bIntoLevel && ImGui::Button("Continue in background"))
			{
				Import.ResetSession();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
			return;
		}

		ImGui::TextUnformatted("Import the assets described by an FBX Scene source.");
		ImGui::TextWrapped("One-time import. Reimport is unavailable; use a new destination for later imports.");
		using namespace AssetForge::Builtins;
		bool bOptionsChanged = ImGui::Checkbox("Import Into Level##Placement", &bIntoLevel);
		if (bIntoLevel)
		{
			constexpr const char* Pivots[] = {"Source", "Bounds Center", "Bounds Bottom Center"};
			int Pivot = static_cast<int>(Geometry.Pivot);
			if (ImGui::Combo("Mesh pivot", &Pivot, Pivots, 3))
			{
				Geometry.Pivot = static_cast<ESceneMeshPivot>(Pivot);
				bOptionsChanged = true;
			}
			bOptionsChanged |= ImGui::Checkbox("Bake shared uniform scale into mesh", &Geometry.bBakeUniformScale);
			ImGui::TextWrapped("One Actor per mesh instance. Shared meshes use one pivot. Undo removes Actors only.");
		}
		else ImGui::TextDisabled("Combine all instances into one Static Mesh asset without placing Actors.");
		bOptionsChanged |= ImGui::Checkbox("Bistro surface preset (Specular G = roughness, B = metallic, base alpha = mask)", &bBistroSurface);
		bOptionsChanged |= ImGui::Checkbox("Convert scene units to meters", &Geometry.bConvertSceneUnit);
		ImGui::InputDouble("Import uniform scale", &Geometry.UniformScale, 0.0, 0.0, "%.9g");
		bOptionsChanged |= ImGui::IsItemDeactivatedAfterEdit();
		const bool bScaleValid = std::isfinite(Geometry.UniformScale) && Geometry.UniformScale > 0;
		FAssetImportOptions Options{.MeshMode = bIntoLevel ? EAssetImportMeshMode::Split : EAssetImportMeshMode::Combined,
			.Geometry = Geometry, .bBistroSurface = bBistroSurface};
		if (!bIntoLevel)
		{
			Options.Geometry.Pivot = ESceneMeshPivot::Source;
			Options.Geometry.bBakeUniformScale = false;
		}
		if (bOptionsChanged && bScaleValid)
		{
			if (Import.Session && Import.Session->SetOptions(Options)) Import.bPreviewDirty = true;
			else Import.ResetSession();
		}
		if (Import.Session && !Import.bPreviewDirty && Geometry.bConvertSceneUnit && bScaleValid)
		{
			if (const auto Unit = Import.OutputPreview.SourceMetersPerUnit)
				ImGui::TextDisabled("Source: %.8g m per unit. With import scale: %.8g m.", *Unit, *Unit * Geometry.UniformScale);
			else ImGui::TextDisabled("No unit metadata. Assuming meters.");
		}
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
		if (!Import.Session && !Import.Execution && bSupportedSource && bImportSettingsValid && bScaleValid && DestinationValidation)
		{
			Import.Session = std::make_unique<FSceneImportPreview>(
				SourcePathBuffer.data(), DestinationValidation.DirectoryPath, Coordinates.GetSettings(), Options);
		}
		if (!Import.Session || Import.Session->GetProgress().Phase != EAssetImportPhase::Ready)
		{
			Instances.clear();
			LayoutError.clear();
		}
		else if (bIntoLevel && Instances.empty() && LayoutError.empty())
		{
			auto Layout = Import.Session->GetMeshInstances();
			if (!Layout) LayoutError = Layout.error();
			else if (Layout->empty()) LayoutError = "No mesh instances in the selected scene.";
			else Instances = std::move(*Layout);
		}
		if (!Instances.empty()) ImGui::Text("Actors to place: %zu", Instances.size());
		Import.DrawMaterials(DestinationValidation.DirectoryPath,
			bAllowAssetMutation && DestinationValidation && bSupportedSource && bImportSettingsValid && bScaleValid,
			Callbacks);
		if ((Import.Execution || (Import.Session && Import.Session->IsDone())) && ImGui::Button("Prepare again"))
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
		else if (!bScaleValid) ValidationMessage = "Import uniform scale must be finite and positive.";
		else if (!DestinationValidation) ValidationMessage = FormatContentDirectoryValidation(DestinationValidation);
		else if (bIntoLevel && !FLevelEditorCommands::CanEditLevel(Context, Context.GetLevel()))
			ValidationMessage = "Open an editable level to place Actors.";
		else if (!Import.Session || Import.Session->GetProgress().Phase != EAssetImportPhase::Ready) ValidationMessage = "Scene preparation is not ready.";
		else if (Import.bPreviewDirty) ValidationMessage = "Validating import outputs...";
		else if (!Import.OutputPreview.bSucceeded) ValidationMessage = Import.OutputPreview.Message;
		else if (bIntoLevel) ValidationMessage = LayoutError;
		DrawImportDialogWarning(ValidationMessage);
		ImGui::TextWrapped("Model imports create new assets. Choose an unoccupied output directory.");

		ImGui::Spacing();
		ImGui::Separator();
		if (!bAllowAssetMutation) DrawImportDialogWarning("Asset imports are unavailable during Play.");
		ImGui::BeginDisabled(!bAllowAssetMutation || !Import.OutputPreview.bSucceeded || !ValidationMessage.empty());
		if (ImGui::Button(bIntoLevel ? "Import Into Level" : "Import Scene"))
		{
			if (bIntoLevel) TargetLevel = TObjectKey<DLevel>(Context.GetLevel());
			Import.Submit(DestinationValidation.DirectoryPath, Callbacks);
		}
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
