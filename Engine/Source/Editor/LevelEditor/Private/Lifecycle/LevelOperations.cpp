#include "FLevelEditorToolkit.h"

#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Editor/EditorEngine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "MonaImGui.h"
#include "Panels/SceneViewportPanel.h"
#include "Project/Project.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Transactions/Transactor.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorToolkit::RequestOpenProject(std::string ProjectFile) -> void
	{
		if (!Context) return;
		const auto* Editor = EditorOwner.Get();
		if (!Editor || !Editor->GetCapabilities().bRunTools || PendingLevelRequest)
		{
			SetError("A level transition is already in progress.");
			return;
		}
		BeginTransition(ELevelOperation::OpenProject, std::move(ProjectFile));
	}

	auto FLevelEditorToolkit::RequestOpenLevel(const FSoftObjectPath& Path) -> EAssetCommandResult
	{
		if (!IsEditorOpen() || !Context) return EAssetCommandResult::Unhandled;
		if (const auto* Current = GetCurrentLevelAsset(); Current && Current->GetObjectPath() == Path.ToString())
			return EAssetCommandResult::Handled;
		if (!RequestDeactivate()) return EAssetCommandResult::Unhandled;
		const auto* Editor = EditorOwner.Get();
		if (!Editor || !Editor->GetCapabilities().bRunTools || Editor->IsPlaying()
			|| PendingLevelRequest || (GetEditorLevel() && !CanEditCurrentLevel())) return EAssetCommandResult::Unhandled;
		if (const auto* Package = FindResidentPackage(Path.GetPackagePath()); Package && Package->IsNewlyCreated())
		{
			SetError("Save the target level before opening it.");
			return EAssetCommandResult::Unhandled;
		}
		// Once admitted, this command owns deferred confirmation and any load failure diagnostics.
		BeginTransition(ELevelOperation::OpenLevel, Path.ToString());
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::RequestCloseLevel() -> bool
	{
		return IsEditorOpen() && RequestDeactivate() && CanEditCurrentLevel() && !PendingLevelRequest
			&& BeginTransition(ELevelOperation::CloseLevel);
	}

	auto FLevelEditorToolkit::BeginTransition(ELevelOperation Operation, std::string Path) -> bool
	{
		auto& Request = PendingLevelRequest.emplace(FPendingLevelRequest{
			.Operation = Operation, .SourceLevel = FObjectKey(GetEditorLevel()), .TargetPath = std::move(Path)});
		const auto* Current = GetCurrentLevelAsset();
		if (Operation == ELevelOperation::OpenLevel)
		{
			// LoadEditorMap also retires resident disk-backed maps when leaving the current world.
			for (auto* Package : FEditorFileUtils::GetDirtyPackages(true, false))
				if (!Package->IsNewlyCreated() && (!Current || Current->GetPackage() != Package)) Request.OtherDirtyMaps.emplace_back(Package);
		}
		const bool Dirty = IsCurrentLevelDirty();
		if (!Dirty && Request.OtherDirtyMaps.empty()) return CompletePendingTransition();
		if (Operation == ELevelOperation::OpenLevel) Request.Message = "Save changes before opening " + Request.TargetPath + "?";
		else if (Operation == ELevelOperation::CloseLevel) Request.Message = "Save changes before closing the current level?";
		else Request.Message = "Save changes before opening the project?";
		if (Dirty) Request.Message += Current ? "\n" + Current->GetPackage()->GetPackagePath() : "\nUntitled";
		for (const auto& Map : Request.OtherDirtyMaps) Request.Message += "\n" + Map.Get()->GetPackagePath();
		return true;
	}

	auto FLevelEditorToolkit::IsAwaiting(ELevelRequestPhase Phase) const -> bool
	{
		return PendingLevelRequest && PendingLevelRequest->Phase == Phase;
	}

	auto FLevelEditorToolkit::CloseCurrentLevel() -> bool
	{
		auto* Editor = EditorOwner.Get();
		std::string Error;
		if (Editor && Editor->CloseMap(Error)) return true;
		if (!Error.empty()) SetError(std::move(Error));
		return false;
	}

	auto FLevelEditorToolkit::RequestSaveAs() -> void
	{
		if (!CanEditCurrentLevel() || PendingLevelRequest) return;
		PendingLevelRequest = FPendingLevelRequest{.Operation = ELevelOperation::SaveAs,
			.SourceLevel = FObjectKey(GetEditorLevel()), .Phase = ELevelRequestPhase::EnterSavePath};
	}

	auto FLevelEditorToolkit::DrawLevelDialogs() -> void
	{
		const bool bConfirmUnsaved = IsAwaiting(ELevelRequestPhase::ConfirmUnsaved);
		UnsavedLevelDialog.Draw(bConfirmUnsaved, bConfirmUnsaved && std::exchange(PendingLevelRequest->bOpenDialog, false),
			bConfirmUnsaved ? std::string_view(PendingLevelRequest->Message) : std::string_view{},
			bConfirmUnsaved ? std::string_view(PendingLevelRequest->Error) : std::string_view{},
			[this](EUnsavedLevelDialogDecision Decision) {
				ResolveUnsavedLevel(Decision);
				return !IsAwaiting(ELevelRequestPhase::ConfirmUnsaved);
			});

		if (IsAwaiting(ELevelRequestPhase::EnterSavePath) && std::exchange(PendingLevelRequest->bOpenDialog, false))
			ImGui::OpenPopup("Save Level As");
		if (!ImGui::BeginPopupModal("Save Level As", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
		if (!IsAwaiting(ELevelRequestPhase::EnterSavePath))
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		auto& PathInput = PendingLevelRequest->SaveAsPath;
		ImGui::InputTextWithHint("Package path", "/Game/Maps/Level", PathInput.data(), PathInput.size());
		if (ImGui::Button("Save"))
		{
			FPackagePath Path;
			if (!FPackagePath::TryCreate(PathInput.data(), Path)) PendingLevelRequest->Error = "Enter a valid package path.";
			else SaveLevelAs(Path);
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) PendingLevelRequest.reset();
		if (!IsAwaiting(ELevelRequestPhase::EnterSavePath)) ImGui::CloseCurrentPopup();
		else if (!PendingLevelRequest->Error.empty()) ImGui::TextWrapped("%s", PendingLevelRequest->Error.c_str());
		ImGui::EndPopup();
	}

	auto FLevelEditorToolkit::ResolveUnsavedLevel(EUnsavedLevelDialogDecision Decision) -> bool
	{
		if (Decision == EUnsavedLevelDialogDecision::None || !IsAwaiting(ELevelRequestPhase::ConfirmUnsaved)) return false;
		if (Decision == EUnsavedLevelDialogDecision::Cancel)
		{
			PendingLevelRequest.reset();
			return true;
		}
		auto& Request = *PendingLevelRequest;
		if (FObjectKey(GetEditorLevel()) != Request.SourceLevel)
		{
			CancelStaleRequest();
			return false;
		}
		if (Decision == EUnsavedLevelDialogDecision::Save)
		{
			for (const auto& Map : Request.OtherDirtyMaps)
			{
				auto* Package = Map.Get();
				if (Package && !DEditorLoadingAndSavingUtils::SavePackages(std::array{Package}, true))
				{
					Request.Error = "Could not save " + Package->GetPackagePath() + ". Retry or cancel.";
					return false;
				}
			}
			if (IsCurrentLevelDirty())
			{
				if (!GetCurrentLevelAsset())
				{
					Request.Phase = ELevelRequestPhase::EnterSavePath;
					Request.bOpenDialog = true;
					Request.Error.clear();
					return true;
				}
				if (!SaveCurrentLevel())
				{
					Request.Error = "The current level could not be saved. Retry or cancel.";
					return false;
				}
			}
		}
		return CompletePendingTransition();
	}

	auto FLevelEditorToolkit::SaveLevelAs(const FPackagePath& Path) -> bool
	{
		if (!IsEditorOpen() || !Context) return false;
		if (!PendingLevelRequest) return SaveCurrentLevelAs(Path);
		if (!IsAwaiting(ELevelRequestPhase::EnterSavePath)) return false;
		if (FObjectKey(GetEditorLevel()) != PendingLevelRequest->SourceLevel)
		{
			CancelStaleRequest();
			return false;
		}
		std::string Error;
		if (!SaveCurrentLevelAs(Path, &Error))
		{
			PendingLevelRequest->Error = std::move(Error);
			return false;
		}
		return CompletePendingTransition();
	}

	auto FLevelEditorToolkit::CancelStaleRequest() -> void
	{
		PendingLevelRequest.reset();
		SetError("The current level changed while the request was pending.");
	}

	auto FLevelEditorToolkit::CompletePendingTransition() -> bool
	{
		const auto Request = std::exchange(PendingLevelRequest, std::nullopt);
		switch (Request->Operation)
		{
		case ELevelOperation::OpenLevel: return FEditorFileUtils::LoadMap(Request->TargetPath);
		case ELevelOperation::CloseLevel: return CloseCurrentLevel();
		case ELevelOperation::OpenProject: RelaunchEditorForProject(Request->TargetPath); break;
		case ELevelOperation::SaveAs: break;
		}
		return true;
	}

	auto FLevelEditorToolkit::GetEditorLevel() const -> DLevel*
	{
		const auto* Editor = Context ? EditorOwner.Get() : nullptr;
		const auto* World = Editor ? Editor->GetEditorWorld() : nullptr;
		return World ? World->GetCurrentLevel() : nullptr;
	}

	auto FLevelEditorToolkit::GetCurrentLevelAsset() const -> DWorld*
	{
		const auto* Editor = Context ? EditorOwner.Get() : nullptr;
		auto* World = Editor ? Editor->GetEditorWorld() : nullptr;
		const auto* Package = World ? Cast<DPackage>(World->GetOuter()) : nullptr;
		return Package && Package->IsAssetPackage() ? World : nullptr;
	}

	auto FLevelEditorToolkit::IsCurrentLevelDirty() const -> bool
	{
		if (const auto* Asset = GetCurrentLevelAsset()) return Asset->GetPackage()->IsDirty();
		const auto* Level = GetEditorLevel();
		return Level && !Level->GetActors().empty();
	}

	auto FLevelEditorToolkit::CanEditCurrentLevel() const -> bool
	{
		const auto* Editor = Context ? EditorOwner.Get() : nullptr;
		if (!Editor || !SceneViewportPanel || !Editor->GetCapabilities().bEditWorld || !GetEditorLevel()) return false;
		const auto* Gizmo = SceneViewportPanel->GetTransformGizmo();
		const auto* Transactions = Editor->GetTransactor();
		return !(Gizmo && Gizmo->IsDragging()) && (!Transactions || (Transactions->CanTransact() && !Transactions->IsActive()));
	}

	auto FLevelEditorToolkit::SaveCurrentLevelAs(const FPackagePath& Path, std::string* OutError) -> bool
	{
		if (!CanEditCurrentLevel())
		{
			if (OutError) *OutError = "Saving the level requires an idle editor with no unfinished edit or recovery.";
			return false;
		}
		auto* Editor = EditorOwner.Get();
		std::string Error;
		if (Editor->SaveMapAs(Path, Error)) return true;
		if (OutError) *OutError = Error.empty() ? "The current level could not be saved." : std::move(Error);
		else if (!Error.empty()) SetError(std::move(Error));
		return false;
	}

	auto FLevelEditorToolkit::SaveCurrentLevel() -> bool
	{
		EditorError.clear();
		const auto* World = GetCurrentLevelAsset();
		if (!World || !CanEditCurrentLevel())
		{
			SetError("Saving the level requires an idle editor with no unfinished edit or recovery.");
			return false;
		}
		const TStrongObjectPtr<DPackage> Package(World->GetPackage());
		WorkspaceSettings.CaptureViewportState(*Context, *SceneViewportPanel);
		WorkspaceSettings.Save(SceneViewportPanel);
		const auto Result = SavePackageDetailed(Package.Get());
		const bool Saved = Result.Succeeded();
		if (!Saved)
		{
			SetError((Result.Error ? Result.Error->ToString() : std::string{}));
			return false;
		}
		return true;
	}

} // namespace Durin::LevelEditor
