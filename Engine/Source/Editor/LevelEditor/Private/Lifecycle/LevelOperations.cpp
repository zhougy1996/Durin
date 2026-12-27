#include "FLevelEditorToolkit.h"

#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Editor/EditorEngine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Panels/SceneViewportPanel.h"
#include "Panels/MonaDetails.h"
#include "Project/Project.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Toolkits/ToolkitManager.h"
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
		const auto* Editor = EditorOwner.Get();
		if (!Editor || !Editor->GetCapabilities().bRunTools || PendingLevelRequest) return EAssetCommandResult::Unhandled;
		if (Editor->IsPlaying())
		{
			SetError("Stop Play in Editor before opening a level.");
			return EAssetCommandResult::Unhandled;
		}
		if (const auto* Package = FindResidentPackage(Path.GetPackagePath()); Package && Package->IsNewlyCreated())
		{
			SetError("Save the target level before opening it.");
			return EAssetCommandResult::Unhandled;
		}
		if (!RequestDeactivate()) return EAssetCommandResult::Unhandled;
		if (GetEditorLevel() && !CanEditCurrentLevel())
		{
			SetError("Finish the current edit or transaction recovery before opening a level.");
			return EAssetCommandResult::Unhandled;
		}
		BeginTransition(ELevelOperation::OpenLevel, Path.ToString());
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::RequestCloseLevel() -> EAssetCommandResult
	{
		if (!IsEditorOpen() || PendingLevelRequest || !RequestDeactivate() || !CanEditCurrentLevel())
			return EAssetCommandResult::Unhandled;
		BeginTransition(ELevelOperation::CloseLevel);
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::BeginTransition(ELevelOperation Operation, std::string Path) -> void
	{
		auto& Request = PendingLevelRequest.emplace(FPendingLevelRequest{
			.Operation = Operation, .SourceLevel = FObjectKey(GetEditorLevel()), .TargetPath = std::move(Path)});
		Request.OtherDirtyMaps = GetOtherDirtyMaps(Operation);
		if (!IsCurrentLevelDirty() && Request.OtherDirtyMaps.empty())
		{
			CompletePendingTransition();
			return;
		}
		EnterUnsavedConfirmation();
	}

	auto FLevelEditorToolkit::EnterUnsavedConfirmation() -> void
	{
		auto& Request = *PendingLevelRequest;
		std::string Message;
		if (Request.Operation == ELevelOperation::OpenLevel) Message = "Save changes before opening " + Request.TargetPath + "?";
		else if (Request.Operation == ELevelOperation::CloseLevel) Message = "Save changes before closing the current level?";
		else Message = "Save changes before opening the project?";
		if (IsCurrentLevelDirty())
		{
			const auto* Current = GetCurrentLevelAsset();
			Message += Current ? "\n" + Current->GetPackage()->GetPackagePath() : "\nUntitled";
		}
		for (const auto& Map : Request.OtherDirtyMaps) Message += "\n" + Map.Get()->GetPackagePath();
		SaveDialogs.PrepareUnsavedPrompt(std::move(Message));
		Request.Phase = ELevelRequestPhase::ConfirmUnsaved;
	}

	auto FLevelEditorToolkit::EnterSaveAs() -> void
	{
		SaveDialogs.ResetSaveAsForm();
		PendingLevelRequest->Phase = ELevelRequestPhase::EnterSavePath;
	}

	auto FLevelEditorToolkit::GetOtherDirtyMaps(ELevelOperation Operation) const -> std::vector<TWeakObjectPtr<DPackage>>
	{
		auto* Editor = EditorOwner.Get();
		if (Operation == ELevelOperation::OpenLevel) return Editor->GetOtherDirtyMapPackagesForLoad();
		return Editor->GetEditedSublevelPackages(true);
	}

	auto FLevelEditorToolkit::RefreshMapConfirmation() -> bool
	{
		auto& Request = *PendingLevelRequest;
		const auto* Editor = EditorOwner.Get();
		if (!Editor || Request.Operation == ELevelOperation::SaveAs) return false;

		auto DirtyMaps = GetOtherDirtyMaps(Request.Operation);
		const bool bNeedsConfirmation = std::ranges::any_of(DirtyMaps, [&](const auto& Map) {
			return !std::ranges::contains(Request.OtherDirtyMaps, Map.GetKey(), &TWeakObjectPtr<DPackage>::GetKey);
		});
		Request.OtherDirtyMaps = std::move(DirtyMaps);
		if (bNeedsConfirmation)
		{
			Request.SourceLevel = FObjectKey(GetEditorLevel());
			EnterUnsavedConfirmation();
		}
		return bNeedsConfirmation;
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

	auto FLevelEditorToolkit::RequestSaveAs() -> EAssetCommandResult
	{
		if (!IsEditorOpen() || PendingLevelRequest || !CanEditCurrentLevel()) return EAssetCommandResult::Unhandled;
		PendingLevelRequest = FPendingLevelRequest{.Operation = ELevelOperation::SaveAs,
			.SourceLevel = FObjectKey(GetEditorLevel())};
		EnterSaveAs();
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::DrawSaveDialogs() -> void
	{
		SaveDialogs.DrawUnsaved(IsAwaiting(ELevelRequestPhase::ConfirmUnsaved),
			[this](EUnsavedLevelDialogDecision Decision) {
				ResolveUnsavedLevel(Decision);
				return !IsAwaiting(ELevelRequestPhase::ConfirmUnsaved);
			});

		SaveDialogs.DrawSaveAs(IsAwaiting(ELevelRequestPhase::EnterSavePath),
			[this](const FPackagePath& Path) {
				SubmitSavePath(Path);
				return !IsAwaiting(ELevelRequestPhase::EnterSavePath);
			},
			[this] { PendingLevelRequest.reset(); });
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
		if (RefreshMapConfirmation()) return false;
		if (Decision == EUnsavedLevelDialogDecision::Save)
		{
			for (const auto& Map : Request.OtherDirtyMaps)
			{
				auto* Package = Map.Get();
				if (Package && !DEditorLoadingAndSavingUtils::SavePackages(std::array{Package}, true))
				{
					SaveDialogs.SetError("Could not save " + Package->GetPackagePath() + ". Retry or cancel.");
					return false;
				}
			}
			if (IsCurrentLevelDirty())
			{
				if (!GetCurrentLevelAsset())
				{
					EnterSaveAs();
					return true;
				}
				if (!SaveCurrentLevel())
				{
					SaveDialogs.SetError("The current level could not be saved. Retry or cancel.");
					return false;
				}
			}
		}
		return CompletePendingTransition();
	}

	auto FLevelEditorToolkit::SubmitSavePath(const FPackagePath& Path) -> bool
	{
		if (!IsEditorOpen() || !Context || !IsAwaiting(ELevelRequestPhase::EnterSavePath)) return false;
		if (FObjectKey(GetEditorLevel()) != PendingLevelRequest->SourceLevel)
		{
			CancelStaleRequest();
			return false;
		}
		if (!CanEditCurrentLevel())
		{
			SaveDialogs.SetError("Saving the level requires an idle editor with no unfinished edit or recovery.");
			return false;
		}
		std::string Error;
		if (!EditorOwner.Get()->SaveMapAs(Path, Error))
		{
			SaveDialogs.SetError(Error.empty() ? "The current level could not be saved." : std::move(Error));
			return false;
		}
		if (RefreshMapConfirmation()) return true;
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
		case ELevelOperation::OpenProject:
			// An asset window can start a close while the map prompt is open.
			for (const auto& Toolkit : FToolkitManager::Get().GetToolkits(GetAssetEditorSubsystem()))
			{
				if (!Toolkit->PrepareForExit())
				{
					SetError("Finish the pending editor operation before switching projects.");
					return false;
				}
			}
			RelaunchEditorForProject(Request->TargetPath);
			break;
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

	auto FLevelEditorToolkit::SaveCurrentLevel() -> bool
	{
		if (MonaDetails && !MonaDetails->Settle(true)) return false;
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
		const auto DirtyChildren = EditorOwner.Get()->GetEditedSublevelPackages(true);
		for (const auto& Child : DirtyChildren)
			if (auto* ChildPackage = Child.Get(); ChildPackage && !DEditorLoadingAndSavingUtils::SavePackages(std::array{ChildPackage}, true))
			{
				SetError("Could not save " + ChildPackage->GetPackagePath());
				return false;
			}
		if (!DirtyChildren.empty() && !Package->IsDirty()) return true;
		const auto Result = DEditorLoadingAndSavingUtils::SavePackage(Package.Get());
		const bool Saved = Result.Succeeded();
		if (!Saved)
		{
			SetError((Result.Error ? Result.Error->ToString() : std::string{}));
			return false;
		}
		return true;
	}

} // namespace Durin::LevelEditor
