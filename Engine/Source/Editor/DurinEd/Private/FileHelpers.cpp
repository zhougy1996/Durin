#include "FileHelpers.h"
#include "Profiling/Profiling.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Editor/EditorEngine.h"
#include "Engine/World.h"
#include "Asset/PackageSerialization.h"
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
			for (auto* Package : Input)
				if (IsSaveCandidate(Package)
					&& (!OnlyDirty || Package->IsDirty()) && !std::ranges::contains(Result, Package)) Result.push_back(Package);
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

	auto DEditorLoadingAndSavingUtils::SavePackage(DPackage* Package) -> FSavePackageResult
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
		if (Package) GetDefaultThumbnailManager().PrepareThumbnailsForSave(*Package);
		return SavePackageDetailed(Package);
	}

	namespace
	{
		using Files = FEditorFileUtils;

		auto InternalSavePackages(std::span<DPackage* const> Input, const Files::FPromptForCheckoutAndSaveParams& Params)
			-> Files::EPromptReturnCode
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Editor.Save.Batch");
			CheckGameThread();
			const auto Packages = FilterPackages(Input, Params.bCheckDirty);
			if (Params.OutFailedPackages) Params.OutFailedPackages->clear();
			if (Packages.empty()) return Files::PR_Success;
			std::vector<TStrongObjectPtr<DObject>> Owners;
			for (auto* Package : Packages)
			{
				Owners.emplace_back(Package);
				for (auto* Asset : Package->GetTopLevelAssets()) Owners.emplace_back(Asset);
			}
			if (Params.bPromptToSave)
			{
				const auto Prompt = SavePrompt;
				const auto Decision = Prompt ? Prompt(Packages, Params) : Files::PR_Cancelled;
				if (Decision != Files::PR_Success)
					return Decision == Files::PR_Declined && !Params.bCanBeDeclined ? Files::PR_Cancelled : Decision;
			}

			auto Status = Files::PR_Success;
			for (auto* Package : Packages)
			{
				const auto Path = Package->GetPackagePathIdentity();
				for (;;)
				{
					std::string Error;
					bool bCanRetry = false;
					if (!IsSaveCandidate(Package) || Package->GetPackagePathIdentity() != Path)
						Error = "The selected package is no longer available.";
					else
					{
						const auto Written = DEditorLoadingAndSavingUtils::SavePackage(Package);
						if (Written) break;
						Error = Written.Error->ToString();
						bCanRetry = Written.State == EPackageWriteState::NotCommitted;
					}
					const auto Message = Path.ToString() + ": " + Error;
					const auto Prompt = SaveFailurePrompt;
					const auto Action = bCanRetry && Params.bPromptToSave && Prompt ? Prompt(Message) : Files::ESaveFailureAction::Continue;
					if (Action == Files::ESaveFailureAction::Retry) continue;
					FFeedbackContext::Get().Error(Message);
					if (Params.OutFailedPackages) Params.OutFailedPackages->push_back(Package);
					if (Action == Files::ESaveFailureAction::Cancel) return Files::PR_Cancelled;
					Status = Files::PR_Failure;
					break;
				}
			}
			return Status;
		}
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
