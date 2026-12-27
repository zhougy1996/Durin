#pragma once
#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Import/AssetImportOperation.h"

namespace Durin
{
	class DAssetImportTask;
	struct FAssetImportInputs;
	// AssetTools supplies the adapter and editor ticks. DurinEd drives each submission to completion.
	struct FAssetImportTaskAccess
	{
		DURINED_API static auto Begin(DAssetImportTask& Task, bool ForceAsync) -> const FAssetImportInputs*;
		DURINED_API auto Attach(const TStrongObjectPtr<DAssetImportTask>& Owner,
			std::unique_ptr<IAssetImportOperation> Operation, uint64 Adapter) -> std::shared_ptr<FImportResult>;
		DURINED_API static auto CompleteSynchronous(DAssetImportTask& Task, const TStrongObjectPtr<DObject>& Object) -> void;
		DURINED_API auto Tick() -> void;
		DURINED_API auto CancelAndDrain(uint64 Adapter = 0) -> void;
	private:
		friend class FImportResult;
		friend class IAssetImportOperation;
		struct FActiveImport
		{
			uint64 Adapter;
			TStrongObjectPtr<DAssetImportTask> Task;
			std::unique_ptr<IAssetImportOperation> Operation;
		};
		uint64 NextSubmission = 0;
		std::map<uint64, FActiveImport> ActiveImports;
		auto ForEachActiveImport(auto Visit) -> void;
		static auto Advance(const FActiveImport& Active, bool bBlockingWait) -> void;
		static auto Complete(DAssetImportTask& Task, std::span<const TStrongObjectPtr<DObject>> Objects) -> void;
	};
}
