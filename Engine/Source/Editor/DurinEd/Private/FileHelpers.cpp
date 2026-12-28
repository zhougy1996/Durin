#include "FileHelpers.h"
#include "Notifications/Notification.h"
#include "TickableEditorObject.h"
#include "Profiling/Profiling.h"
#include "Editor/EditorEngine.h"
#include "Engine/World.h"
#include "Asset/PackageSaveBatch.h"
#include "Asset/Load.h"
#include "Templates/GuardValue.h"
#include "DObject/AssetPath.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FeedbackContext.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		FEditorFileUtils::FSavePrompt SavePrompt;
		FEditorFileUtils::FSaveFailurePrompt SaveFailurePrompt;
		bool Prompting = false;

		auto IsSaveCandidate(const DPackage* Package) -> bool
		{
			return Package && !Package->IsPendingKill() && Package->IsAssetPackage()
				&& !Package->IsGraphPrivate() && !Package->HasAnyObjectFlags(EObjectFlags::Transient);
		}

		auto FilterPackages(std::span<DPackage* const> Input, bool OnlyDirty) -> std::vector<DPackage*>
		{
			std::vector<DPackage*> Result;
			std::unordered_set<DPackage*> Seen;
			for (auto* Package : Input)
				if (IsSaveCandidate(Package)
					&& (!OnlyDirty || Package->IsDirty()) && Seen.insert(Package).second) Result.push_back(Package);
			return Result;
		}
	}

	auto FEditorFileUtils::GetDirtyPackages(bool Maps, bool Content) -> std::vector<DPackage*>
	{
		std::vector<DPackage*> Result;
		for (auto* Package : GDObjectArray.GetObjectsOfClass<DPackage>(EObjectQueryScope::LiveOnly))
			if (IsSaveCandidate(Package) && Package->IsDirty())
			{
				const bool Map = std::ranges::any_of(Package->GetTopLevelAssets(), [](auto* Asset) { return Cast<DWorld>(Asset) != nullptr; });
				if (Map ? Maps : Content) Result.push_back(Package);
			}
		return Result;
	}

	auto FEditorFileUtils::LoadMap(const std::string& Filename) -> bool
	{
		CheckGameThread();
		auto* Editor = GEditor;
		if (!Editor) return false;
		if (!Editor->GetCapabilities().bRunTools || Editor->IsPlaying())
		{ FFeedbackContext::Get().Error("Map loading requires an idle editor outside Play in Editor."); return false; }
		FSoftObjectPath Path;
		if (!FSoftObjectPath::TryCreate(Filename, Path))
		{ FFeedbackContext::Get().Error("Invalid map path: " + Filename); return false; }
		return Editor->Map_Load(Path);
	}

	auto DEditorLoadingAndSavingUtils::LoadMap(const std::string& Filename) -> DWorld*
	{
		return FEditorFileUtils::LoadMap(Filename) ? GEditor->GetEditorWorld() : nullptr;
	}

	static auto PrepareEditorSave(DPackage* Package) -> FSavePackageResult
	{
		CheckGameThread();
		if (Package && !Package->IsFullyLoaded())
		{
			const auto Path = Package->GetPackagePathIdentity();
			std::optional<UnifiedError::FError> Error;
			if (LoadPackage(Path, &Error) != Package || !Package->IsFullyLoaded())
			{
				if (!Error) Error.emplace(AssetLoadErrors::InUse, "Cannot complete the selected package before saving.");
				return {.Error = std::move(Error)};
			}
		}
		return {};
	}

	auto DEditorLoadingAndSavingUtils::SavePackage(DPackage* Package) -> FSavePackageResult
	{
		if (auto Ready = PrepareEditorSave(Package); !Ready) return Ready;
		return SavePackageDetailed(Package);
	}

	auto DEditorLoadingAndSavingUtils::SavePackagesDetailed(std::span<DPackage* const> Packages,
		std::function<bool()> CanContinue) -> FAssetBatchSaveResult
	{
		FAssetSaveBatch Batch(Packages);
		Batch.Prepare = PrepareEditorSave;
		Batch.CanContinue = std::move(CanContinue);
		return Batch.Finish();
	}

	namespace
	{
		using Files = FEditorFileUtils;

		auto StartEditorSave(std::span<DPackage* const> Packages, const Files::FPromptForCheckoutAndSaveParams& Params,
			std::unique_ptr<FAssetSaveBatch>& Batch) -> Files::EPromptReturnCode
		{
			// Pin the frozen selection before invoking arbitrary prompt callbacks.
			Batch = std::make_unique<FAssetSaveBatch>(Packages);
			Batch->Prepare = PrepareEditorSave;
			if (!Params.bPromptToSave) return Files::PR_Success;
			Batch->ShouldRetry = [Owner = Batch.get()](const FAssetPackageOutcome& Row) {
				const auto Prompt = SaveFailurePrompt;
				if (!Prompt) return false;
				TGuardValue Guard(Prompting, true);
				const auto Action = Prompt(Row.Path.ToString() + ": " + Row.Result.Error->ToString());
				if (Action == Files::ESaveFailureAction::Cancel) Owner->Cancel();
				return Action == Files::ESaveFailureAction::Retry;
			};
			const auto Prompt = SavePrompt;
			const auto Decision = Prompt ? Prompt(Packages, Params) : Files::PR_Cancelled;
			return Decision == Files::PR_Declined && !Params.bCanBeDeclined ? Files::PR_Cancelled : Decision;
		}

		auto InternalSavePackages(std::span<DPackage* const> Input, const Files::FPromptForCheckoutAndSaveParams& Params)
			-> Files::EPromptReturnCode
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Editor.Save.Batch");
			CheckGameThread();
			const auto Packages = FilterPackages(Input, Params.bCheckDirty);
			if (Params.OutFailedPackages) Params.OutFailedPackages->clear();
			if (Packages.empty()) return Files::PR_Success;
			std::unique_ptr<FAssetSaveBatch> Batch;
			if (auto Decision = StartEditorSave(Packages, Params, Batch); Decision != Files::PR_Success) return Decision;
			const auto Report = Batch->Finish();
			for (size_t Index = 0; Index < Report.Outcomes.size(); ++Index)
			{
				const auto& Row = Report.Outcomes[Index];
				if (!Row.Result.Error || Row.Result.Error->Is(AssetWriteErrors::Cancelled)) continue;
				FFeedbackContext::Get().Error(Row.Path.ToString() + ": " + Row.Result.Error->ToString());
				if (Params.OutFailedPackages) Params.OutFailedPackages->push_back(Packages[Index]);
			}
			if (Batch->IsCanceled()) return Files::PR_Cancelled;
			return Report ? Files::PR_Success : Files::PR_Failure;
		}
	}

	struct DEditorEngine::FSaveAllTask final : FTickableEditorObject
	{
		DEditorEngine& Editor;
		std::unique_ptr<FAssetSaveBatch> Batch;
		FNotificationId Progress = 0;

		FSaveAllTask(DEditorEngine& InEditor, std::unique_ptr<FAssetSaveBatch> InBatch)
			: Editor(InEditor), Batch(std::move(InBatch)) {}

		auto GetTickableEditor() const -> DEditorEngine* override { return &Editor; }

		auto Tick(float) noexcept -> void override
		{
			// A retry prompt can initiate shutdown. Pin the task across user callbacks.
			const auto KeepAlive = Editor.PendingSaveAll;
			const auto Before = Batch->NumCompleted();
			const bool Done = Batch->Tick();
			if (Editor.PendingSaveAll != KeepAlive) return;
			auto& Notifications = Editor.GetNotificationManager();
			if (!Done)
			{
				const auto Completed = Batch->NumCompleted();
				if (Completed != Before)
					Notifications.UpdateProgress(Progress, float(Completed) / float(Batch->NumPackages()),
						std::format("Saving packages ({}/{})", Completed, Batch->NumPackages()));
				return;
			}

			const auto Report = Batch->Finish();
			const auto Saved = std::ranges::count_if(Report.Outcomes,
				[](const auto& Row) { return IsPackageSaveCommitted(Row.Result); });
			const auto Summary = std::format("Saved {} of {} packages.", Saved, Report.Outcomes.size());
			if (const auto* Failure = Report.FirstFailure())
				Notifications.FailProgress(Progress, Summary + " " + Failure->Path.ToString() + ": " + Failure->Result.Error->ToString());
			else if (Batch->IsCanceled()) Notifications.CancelProgress(Progress, Summary);
			else Notifications.CompleteProgress(Progress, Summary);
			Editor.PendingSaveAll.reset();
			Editor.OnSaveAllFinished.Broadcast();
		}
	};

	auto DEditorEngine::SaveAllPackages() -> void
	{
		CheckGameThread();
		auto CanSave = [this] {
			return GetCapabilities().bEditWorld && CanTransact() && !GetTransactor()->IsActive();
		};
		if (PendingSaveAll || Prompting || !AreEditorSubsystemsInitialized() || !CanSave()) return;
		TGuardValue Guard(Prompting, true);
		const auto Packages = Files::GetDirtyPackages(true, true);
		if (Packages.empty()) return;
		std::unique_ptr<FAssetSaveBatch> Batch;
		if (StartEditorSave(Packages, {.bCheckDirty = true, .bPromptToSave = true, .bCanBeDeclined = false,
			.Title = "Save All Packages", .Message = "Save changes to these packages?"}, Batch) != Files::PR_Success
			|| !CanSave()) return;

		Batch->CanContinue = CanSave;
		PendingSaveAll = std::make_shared<FSaveAllTask>(*this, std::move(Batch));
		PendingSaveAll->Progress = GetNotificationManager().BeginProgress({
			.Message = "Saving packages...", .Progress = 0.f,
			.Cancel = [Weak = std::weak_ptr(PendingSaveAll)] {
				if (auto Task = Weak.lock()) Task->Batch->Cancel();
			}});
	}

	auto DEditorLoadingAndSavingUtils::SavePackages(std::span<DPackage* const> Input, bool OnlyDirty) -> bool
	{ return InternalSavePackages(Input, {.bCheckDirty = OnlyDirty}) == Files::PR_Success; }

	auto FEditorFileUtils::SetSavePrompt(FSavePrompt Prompt, FSaveFailurePrompt OnFailure) -> void
	{
		CheckGameThread();
		SavePrompt = std::move(Prompt);
		SaveFailurePrompt = std::move(OnFailure);
	}

	auto FEditorFileUtils::SaveDirtyPackages(bool bPromptUserToSave, bool bSaveMapPackages, bool bSaveContentPackages) -> bool
	{
		const auto Result = PromptForCheckoutAndSave(GetDirtyPackages(bSaveMapPackages, bSaveContentPackages),
			{.bCheckDirty = true, .bPromptToSave = bPromptUserToSave});
		return Result == PR_Success || Result == PR_Declined;
	}

	auto FEditorFileUtils::PromptForCheckoutAndSave(std::span<DPackage* const> Input,
		const FPromptForCheckoutAndSaveParams& Params) -> EPromptReturnCode
	{
		CheckGameThread();
		if (!Params.bPromptToSave) return InternalSavePackages(Input, Params);
		if (Prompting) return PR_Cancelled;
		TGuardValue Guard(Prompting, true);
		return InternalSavePackages(Input, Params);
	}

	auto DEditorLoadingAndSavingUtils::SavePackagesWithDialog(std::span<DPackage* const> Packages, bool Dirty) -> bool
	{ return Files::PromptForCheckoutAndSave(Packages, {.bCheckDirty = Dirty, .bPromptToSave = true}) == Files::PR_Success; }
	auto DEditorLoadingAndSavingUtils::SaveDirtyPackages(bool Maps, bool Content) -> bool
	{ return SavePackages(Files::GetDirtyPackages(Maps, Content), true); }
	auto DEditorLoadingAndSavingUtils::SaveDirtyPackagesWithDialog(bool Maps, bool Content) -> bool
	{ return SavePackagesWithDialog(Files::GetDirtyPackages(Maps, Content), true); }
}
