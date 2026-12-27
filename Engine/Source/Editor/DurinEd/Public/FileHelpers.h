#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class DPackage;
	class DWorld;
	struct FSavePackageResult;
	struct FAssetBatchSaveResult;
	class FAssetSaveBatch;

	// Editor loading and saving policy. Filtering an empty set succeeds; failures preserve prior committed files.
	class DEditorLoadingAndSavingUtils
	{
	public:
		// Synchronous, noninteractive load; nullptr means failure, including blank-map recovery.
		DURINED_API static auto LoadMap(const std::string& Filename) -> DWorld*;
		DURINED_API static auto SavePackage(DPackage* Package) -> FSavePackageResult;
		DURINED_API static auto SavePackagesDetailed(std::span<DPackage* const> Packages,
			std::function<bool()> CanContinue = {}) -> FAssetBatchSaveResult;
		DURINED_API static auto SavePackages(std::span<DPackage* const> Packages, bool bOnlyDirty) -> bool;
		DURINED_API static auto SavePackagesWithDialog(std::span<DPackage* const> Packages, bool bOnlyDirty) -> bool;
		DURINED_API static auto SaveDirtyPackages(bool bSaveMapPackages, bool bSaveContentPackages) -> bool;
		DURINED_API static auto SaveDirtyPackagesWithDialog(bool bSaveMapPackages, bool bSaveContentPackages) -> bool;
	};

	// Prompt outcomes describe the user decision separately from partial file persistence.
	class FEditorFileUtils
	{
	public:
		// Loaded, dirty asset packages eligible for saving; excludes graph-private packages.
		DURINED_API static auto GetDirtyPackages(bool bSaveMapPackages, bool bSaveContentPackages) -> std::vector<DPackage*>;
		// Loads a saved map by object or package path; never prompts to save dirty packages.
		DURINED_API static auto LoadMap(const std::string& Filename) -> bool;
		enum EPromptReturnCode { PR_Success, PR_Failure, PR_Declined, PR_Cancelled };
		struct FPromptForCheckoutAndSaveParams
		{
			bool bCheckDirty = false;
			bool bPromptToSave = false;
			bool bCanBeDeclined = true;
			std::string Title = "Save Content";
			std::string Message = "Select Content to Save";
			std::vector<DPackage*>* OutFailedPackages = nullptr;
		};
		// The host must outlive its binding. An unavailable requested prompt cancels.
		using FSavePrompt = std::function<EPromptReturnCode(std::span<DPackage* const>, const FPromptForCheckoutAndSaveParams&)>;
		enum class ESaveFailureAction { Retry, Continue, Cancel };
		using FSaveFailurePrompt = std::function<ESaveFailureAction(std::string_view)>;
		// The host ticks the returned owner and consumes its final report before exit.
		DURINED_API static auto BeginSaveAll() -> std::unique_ptr<FAssetSaveBatch>;
		DURINED_API static auto SetSavePrompt(FSavePrompt Prompt, FSaveFailurePrompt OnFailure = {}) -> void;
		[[nodiscard]] DURINED_API static auto SaveDirtyPackages(bool bPromptUserToSave,
			bool bSaveMapPackages, bool bSaveContentPackages) -> bool;
		DURINED_API static auto PromptForCheckoutAndSave(std::span<DPackage* const> Packages,
			const FPromptForCheckoutAndSaveParams& Params) -> EPromptReturnCode;
	};
}
