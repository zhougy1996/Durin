#include "FLevelEditorToolkit.h"

#include "Asset/Load.h"
#include "Notifications/Notification.h"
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
#include "Profiling/Profiling.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Transactions/Transactor.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorToolkit::RequestOpenLevel(const FSoftObjectPath& Path) -> EAssetCommandResult
	{
		if (!IsEditorOpen() || !Context) return EAssetCommandResult::Unhandled;
		if (PendingLevelRequest && PendingLevelRequest->MapChangeId && !CancelLevelOpen())
			return EAssetCommandResult::Unhandled;
		if (const auto* Current = GetCurrentLevelAsset(); Current && Current->GetObjectPath() == Path.ToString())
			return EAssetCommandResult::Handled;
		const auto* Editor = EditorOwner.Get();
		if (!Editor || !Editor->GetCapabilities().bRunTools || HasPendingOperation()) return EAssetCommandResult::Unhandled;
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
		if (!IsEditorOpen() || HasPendingOperation() || !RequestDeactivate() || !CanEditCurrentLevel())
			return EAssetCommandResult::Unhandled;
		BeginTransition(ELevelOperation::CloseLevel);
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::BeginTransition(ELevelOperation Operation, std::string Path) -> void
	{
		auto& Request = PendingLevelRequest.emplace(FPendingLevelRequest{
			.Operation = Operation, .SourceLevel = FObjectKey(GetEditorLevel()), .TargetPath = std::move(Path)});
		Request.OtherDirtyMaps = GetOtherDirtyMaps(Operation);
		Request.bCurrentDirty = IsCurrentLevelDirty();
		if (!Request.bCurrentDirty && Request.OtherDirtyMaps.empty())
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
		else Message = "Save changes before closing the current level?";
		if (IsCurrentLevelDirty())
		{
			const auto* Current = GetCurrentLevelAsset();
			Message += Current ? "\n" + Current->GetPackage()->GetPackagePath() : "\nUntitled";
		}
		for (const auto& Map : Request.OtherDirtyMaps) Message += "\n" + Map.Get()->GetPackagePath();
		Request.Dialog = FLevelSaveDialog::Create(std::move(Message));
	}

	auto FLevelEditorToolkit::EnterSaveAs() -> void
	{
		PendingLevelRequest->Dialog = FLevelSaveDialog::Create();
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
		const bool bCurrentDirty = IsCurrentLevelDirty();
		const bool bNeedsConfirmation = (bCurrentDirty && !Request.bCurrentDirty) || std::ranges::any_of(DirtyMaps, [&](const auto& Map) {
			return !std::ranges::contains(Request.OtherDirtyMaps, Map.GetKey(), &TWeakObjectPtr<DPackage>::GetKey);
		});
		Request.bCurrentDirty = bCurrentDirty;
		Request.OtherDirtyMaps = std::move(DirtyMaps);
		if (bNeedsConfirmation)
		{
			Request.SourceLevel = FObjectKey(GetEditorLevel());
			EnterUnsavedConfirmation();
		}
		return bNeedsConfirmation;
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
		if (!IsEditorOpen() || HasPendingOperation() || !RequestDeactivate() || !CanEditCurrentLevel()) return EAssetCommandResult::Unhandled;
		PendingLevelRequest = FPendingLevelRequest{.Operation = ELevelOperation::SaveAs,
			.SourceLevel = FObjectKey(GetEditorLevel())};
		EnterSaveAs();
		return EAssetCommandResult::Handled;
	}

	auto FLevelEditorToolkit::UpdateSaveDialog() -> void
	{
		if (!PendingLevelRequest) return;
		auto Dialog = PendingLevelRequest->Dialog;
		if (!Dialog) return;
		const auto Choice = Dialog->TakeDecision();
		if (Choice == EUnsavedLevelDialogDecision::Cancel) PendingLevelRequest.reset();
		else if (FObjectKey(GetEditorLevel()) != PendingLevelRequest->SourceLevel) CancelStaleRequest();
		else if (Choice != EUnsavedLevelDialogDecision::None)
		{
			if (!Dialog->IsSaveAs()) ResolveUnsavedLevel(Choice);
			else
			{
				FPackagePath Path;
				if (Dialog->ReadPath(Path)) SubmitSavePath(Path);
			}
		}
	}

	auto FLevelEditorToolkit::ResolveUnsavedLevel(EUnsavedLevelDialogDecision Decision) -> bool
	{
		if (Decision == EUnsavedLevelDialogDecision::None || !PendingLevelRequest) return false;
		auto& Request = *PendingLevelRequest;
		if (!Request.Dialog || Request.Dialog->IsSaveAs()) return false;
		if (Decision == EUnsavedLevelDialogDecision::Cancel)
		{
			PendingLevelRequest.reset();
			return true;
		}
		if (FObjectKey(GetEditorLevel()) != Request.SourceLevel)
		{
			CancelStaleRequest();
			return false;
		}
		if (GetEditorLevel() && !CanEditCurrentLevel())
		{
			Request.Dialog->SetError("Finish the current edit or recovery before continuing.");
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
					PendingLevelRequest->Dialog->SetError("Could not save " + Package->GetPackagePath() + ". Retry or cancel.");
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
					PendingLevelRequest->Dialog->SetError("The current level could not be saved. Retry or cancel.");
					return false;
				}
			}
		}
		return CompletePendingTransition();
	}

	auto FLevelEditorToolkit::SubmitSavePath(const FPackagePath& Path) -> bool
	{
		if (!IsEditorOpen() || !Context || !PendingLevelRequest) return false;
		if (!PendingLevelRequest->Dialog || !PendingLevelRequest->Dialog->IsSaveAs()) return false;
		if (FObjectKey(GetEditorLevel()) != PendingLevelRequest->SourceLevel)
		{
			CancelStaleRequest();
			return false;
		}
		if (!CanEditCurrentLevel())
		{
			PendingLevelRequest->Dialog->SetError("Saving the level requires an idle editor with no unfinished edit or recovery.");
			return false;
		}
		std::string Error;
		if (!EditorOwner.Get()->SaveMapAs(Path, Error))
		{
			PendingLevelRequest->Dialog->SetError(Error.empty() ? "The current level could not be saved." : std::move(Error));
			return false;
		}
		// Save As publishes a new source World. Resume against its level identity.
		PendingLevelRequest->SourceLevel = FObjectKey(GetEditorLevel());
		if (RefreshMapConfirmation()) return true;
		return CompletePendingTransition();
	}

	auto FLevelEditorToolkit::CancelStaleRequest() -> void
	{
		PendingLevelRequest.reset();
		SetError("The current level changed while the request was pending.");
	}

	auto FLevelEditorToolkit::CancelLevelOpen() -> bool
	{
		auto* Editor = EditorOwner.Get();
		return Editor && PendingLevelRequest && PendingLevelRequest->MapChangeId
			&& Editor->CancelMapOpen(PendingLevelRequest->MapChangeId);
	}

	auto FLevelEditorToolkit::CanCommitLevelOpen(uint64 Id) -> bool
	{
		if (!PendingLevelRequest || PendingLevelRequest->MapChangeId != Id || !IsEditorOpen()) return false;
		const auto& Request = *PendingLevelRequest;
		if (Request.SourceLevel != FObjectKey(GetEditorLevel()) || Request.bEditedWhileLoading
			|| (GetEditorLevel() && !CanEditCurrentLevel()) || (IsCurrentLevelDirty() && !Request.bCurrentDirty))
			return false;
		return std::ranges::all_of(GetOtherDirtyMaps(Request.Operation), [&](const auto& Map) {
			return std::ranges::contains(Request.OtherDirtyMaps, Map.GetKey(), &TWeakObjectPtr<DPackage>::GetKey);
		});
	}

	auto FLevelEditorToolkit::BeginLevelOpen() -> bool
	{
		auto& Request = *PendingLevelRequest;
		FSoftObjectPath Path;
		FSoftObjectPath Resolved;
		if (!FSoftObjectPath::TryCreate(Request.TargetPath, Path)
			|| !ResolveLevelPackage(Path.GetPackagePath(), Resolved) || Resolved != Path)
		{
			PendingLevelRequest.reset();
			SetError("The requested level changed while opening it.");
			return false;
		}
		Request.Dialog.reset();
		Request.bCurrentDirty = IsCurrentLevelDirty();
		Request.OtherDirtyMaps = GetOtherDirtyMaps(Request.Operation);
		EditorError.clear();
		const std::weak_ptr<FLevelEditorToolkit> Weak = std::static_pointer_cast<FLevelEditorToolkit>(shared_from_this());
		Request.MapChangeId = EditorOwner.Get()->RequestMapOpen(Path, [Weak](uint64 Id) {
			const auto Owner = Weak.lock();
			return Owner && Owner->CanCommitLevelOpen(Id);
		}, [Weak](const FMapChangeProgress& Result) {
			const auto Owner = Weak.lock();
			if (!Owner || !Owner->PendingLevelRequest || Owner->PendingLevelRequest->MapChangeId != Result.Id) return;
			const auto Progress = Owner->PendingLevelRequest->Progress;
			Owner->PendingLevelRequest.reset();
			if (auto* Editor = Owner->EditorOwner.Get())
			{
				auto& Notifications = Editor->GetNotificationManager();
				if (Result.Phase == EMapChangePhase::Failed) Notifications.FailProgress(Progress, Result.Diagnostic);
				else if (Result.Phase == EMapChangePhase::Canceled) Notifications.CancelProgress(Progress);
				else Notifications.CompleteProgress(Progress, "Level opened");
			}
			if (Result.Phase == EMapChangePhase::Failed) Owner->SetError(Result.Diagnostic);
		});
		if (Request.MapChangeId)
		{
			Request.Progress = EditorOwner.Get()->GetNotificationManager().BeginProgress({
				.Message = std::format("Opening {}", Path.GetPackagePath().GetPackageName()),
				.Cancel = [Editor = EditorOwner, Id = Request.MapChangeId] {
					if (auto* Host = Editor.Get()) Host->CancelMapOpen(Id);
				},
				.Presentation = ENotificationPresentation::StatusBar});
			return true;
		}
		PendingLevelRequest.reset();
		SetError("The editor cannot start a level change right now.");
		return false;
	}

	auto FLevelEditorToolkit::CompletePendingTransition() -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.CompleteTransition");
		if (PendingLevelRequest->Operation == ELevelOperation::OpenLevel) return BeginLevelOpen();
		const auto Request = std::exchange(PendingLevelRequest, std::nullopt);
		if (Request->Operation == ELevelOperation::CloseLevel) return CloseCurrentLevel();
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
		WorkspaceSettings.Save(SceneViewportPanel.get());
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
