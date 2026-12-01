#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageSerialization.h"
#include "DurinEdAPI.h"
#include "DObject/StrongObjectPtr.h"
#include "Import/AssetImportTypes.h"

namespace Durin
{
	struct FAssetImportReport
	{
		bool bSucceeded = false;
		// Import success describes the live graph, independently of optional persistence.
		std::vector<FPackagePath> ImportedPackages;
		std::optional<FAssetBatchSaveResult> SaveResult;
		std::vector<FImportOutputSummary> Outputs;
		std::vector<FImportDiagnostic> Diagnostics;
		std::string Message;

		explicit operator bool() const { return bSucceeded; }
	};
	enum class EAssetImportPhase : uint8
	{
		Reading, Ready, Building, Preparing, Compiling, Applying, Saving, Finishing, Completed
	};
	struct FAssetImportProgress
	{
		EAssetImportPhase Phase = EAssetImportPhase::Reading;
		std::string Activity;
		size_t Completed = 0;
		size_t Total = 0;
		bool bCancellationRequested = false;
	};

	// Owner-thread progress and cancellation. An observer never drives the operation.
	class FAssetImportStatus
	{
	public:
		auto GetProgress() const -> const FAssetImportProgress& { return Progress; }
		auto GetReport() const -> const FAssetImportReport& { return Result; }
		auto Cancel() -> void
		{
			if (Progress.Phase == EAssetImportPhase::Completed) return;
			bCanceled.store(true);
			Progress.bCancellationRequested = true;
		}
		auto IsCanceled() const -> bool { return bCanceled.load(); }
	protected:
		friend class IAsyncAssetImportResult;
		std::atomic<bool> bCanceled = false;
		FAssetImportProgress Progress;
		FAssetImportReport Result;
	};

	// One accepted adapter run. The report remains readable after the driver retires.
	class FImportResult final : public FAssetImportStatus, public std::enable_shared_from_this<FImportResult>
	{
	public:
		DURINED_API auto WaitUntilDone() const -> void;
		DURINED_API auto OnDone(std::function<void(const FImportResult&)> Callback) -> void;
		auto IsDone() const -> bool { return Progress.Phase == EAssetImportPhase::Completed; }
		// Owner-thread, nonblocking. Published as a batch before completion callbacks.
		DURINED_API auto GetImportedObjects() const -> const std::vector<DObject*>&;
	private:
		friend struct FAssetImportTaskAccess;
		auto Finish() -> void;
		std::function<void(const FImportResult&)> WaitForCompletion;
		std::vector<TStrongObjectPtr<DObject>> ImportedObjects;
		mutable std::vector<DObject*> ObjectView;
		std::function<void(const FImportResult&)> DoneCallback;
	};
}
