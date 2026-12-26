#pragma once
#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Import/AsyncAssetImportResult.h"

namespace Durin
{
	class DAssetImportTask;
	struct FAssetImportInputs;
	// AssetTools alone submits and advances tasks. DurinEd owns all result transitions.
	struct FAssetImportTaskAccess
	{
		DURINED_API static auto Begin(DAssetImportTask& Task, bool ForceAsync) -> const FAssetImportInputs*;
		DURINED_API static auto Attach(DAssetImportTask& Task, std::shared_ptr<IAsyncAssetImportResult> AsyncResult,
		std::function<void(const FImportResult&)> WaitForCompletion, std::function<void()> RetireSubmission) -> void;
		DURINED_API static auto CompleteSynchronous(DAssetImportTask& Task, const TStrongObjectPtr<DObject>& Object) -> void;
		DURINED_API static auto Tick(DAssetImportTask& Task, bool bBlockingWait = false) -> void;
		DURINED_API static auto CancelAndDrain(DAssetImportTask& Task) -> void;
	private:
		static auto Complete(DAssetImportTask& Task, std::span<const TStrongObjectPtr<DObject>> Objects) -> void;
	};
}
